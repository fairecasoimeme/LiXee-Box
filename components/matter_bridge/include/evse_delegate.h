#pragma once

// ============================================================================
// Delegates de l'endpoint Energy EVSE (0x050C) d'une borne OCPP (issue #165) :
//   - EvseDelegate (cluster Energy EVSE 0x0099) : etat, alimentation, defaut,
//     courants, session ; commandes Disable / EnableCharging et ecriture de
//     UserMaximumChargeCurrent ;
//   - EvseModeDelegate (cluster Energy EVSE Mode 0x009D) : un seul mode,
//     "Manuel".
//
// Les valeurs viennent de l'etat OCPP de la borne (main/evse_matter.cpp, via
// matter_bridge_evse_push), toujours sous le verrou de la pile CHIP. Les
// commandes arrivent dans la tache CHIP : comme pour le chauffe-eau
// (water_heater_delegate.h), elles sont transmises au module proprietaire par
// matter_bridge_dispatch_virtual_command(), qui les met en file ; la tache
// CHIP ne parle jamais a la borne elle-meme.
//
// Feature Charging Preferences seule (obligatoire depuis la revision 3 du
// cluster) : SetTargets / GetTargets / ClearTargets gardent les creneaux en
// RAM, NextCharge* restent a null tant que la box ne les applique pas (modes
// Heures creuses / Solaire a venir). Pas de SoC, Plug & Charge ni V2X.
// ============================================================================

#include <app/clusters/energy-evse-server/energy-evse-server.h>
#include <app/clusters/mode-base-server/mode-base-server.h>
#include <app/EventLogging.h>
#include <app/reporting/reporting.h>
#include "matter_bridge.h"

namespace lixee_evse = chip::app::Clusters::EnergyEvse;
namespace lixee_evse_mode = chip::app::Clusters::ModeBase;

class EvseDelegate : public lixee_evse::Delegate
{
public:
    using Status = chip::Protocols::InteractionModel::Status;
    template <typename T> using Nullable = chip::app::DataModel::Nullable<T>;

    EvseDelegate() = default;

    /**
     * Nouvel etat de la borne (verrou de la pile tenu, endpoint initialise) :
     * signale les attributs changes et emet les evenements du cluster.
     */
    void Apply(const matter_evse_state_t &s)
    {
        auto state  = static_cast<lixee_evse::StateEnum>(s.state);
        auto supply = static_cast<lixee_evse::SupplyStateEnum>(s.supply);
        auto fault  = static_cast<lixee_evse::FaultStateEnum>(s.fault);
        Nullable<uint32_t> sid, sdur;
        Nullable<int64_t> sen;
        if (s.has_session) {
            sid.SetNonNull(s.session_id);
            sdur.SetNonNull(s.session_duration_s);
            sen.SetNonNull(s.session_energy_mwh);
        }

        const bool first = !m_applied;
        const bool was_plugged = Plugged(m_state);
        const bool is_plugged = Plugged(state);

        // Evenements : d'apres l'etat precedent (pas au premier etat connu)
        if (!first) {
            if (!was_plugged && is_plugged && s.has_session) {
                lixee_evse::Events::EVConnected::Type e;
                e.sessionID = s.session_id;
                Log(e);
            }
            if (m_state != lixee_evse::StateEnum::kPluggedInCharging &&
                state == lixee_evse::StateEnum::kPluggedInCharging && s.has_session) {
                lixee_evse::Events::EnergyTransferStarted::Type e;
                e.sessionID = s.session_id;
                e.state = state;
                e.maximumCurrent = s.max_ma;
                Log(e);
            }
            if (m_state == lixee_evse::StateEnum::kPluggedInCharging &&
                state != lixee_evse::StateEnum::kPluggedInCharging && !m_session_id.IsNull()) {
                lixee_evse::Events::EnergyTransferStopped::Type e;
                e.sessionID = m_session_id.Value();
                e.state = state;
                e.reason = supply == lixee_evse::SupplyStateEnum::kChargingEnabled
                               ? lixee_evse::EnergyTransferStoppedReasonEnum::kEVStopped
                               : lixee_evse::EnergyTransferStoppedReasonEnum::kEVSEStopped;
                e.energyTransferred = s.session_energy_mwh;
                Log(e);
            }
            if (was_plugged && !is_plugged && !m_session_id.IsNull()) {
                lixee_evse::Events::EVNotDetected::Type e;
                e.sessionID = m_session_id.Value();
                e.state = m_state;
                e.sessionDuration = s.session_duration_s;
                e.sessionEnergyCharged = s.session_energy_mwh;
                Log(e);
            }
            if (fault != m_fault) {
                lixee_evse::Events::Fault::Type e;
                e.sessionID = sid;
                e.state = state;
                e.faultStatePreviousState = m_fault;
                e.faultStateCurrentState = fault;
                Log(e);
            }
        }

        using namespace lixee_evse::Attributes;
        Set(m_state, state, State::Id, first);
        Set(m_supply, supply, SupplyState::Id, first);
        Set(m_fault, fault, FaultState::Id, first);
        Set(m_circuit, s.circuit_ma, CircuitCapacity::Id, first);
        Set(m_min, s.min_ma, MinimumChargeCurrent::Id, first);
        Set(m_max, s.max_ma, MaximumChargeCurrent::Id, first);
        Set(m_user_max, s.user_max_ma, UserMaximumChargeCurrent::Id, first);
        Set(m_session_id, sid, SessionID::Id, first);
        Set(m_session_dur, sdur, SessionDuration::Id, first);
        Set(m_session_energy, sen, SessionEnergyCharged::Id, first);
        // L'echeance de EnableCharging ne tombe qu'au debranchement, sur Disable
        // ou a l'echeance (TakeExpired) : pas sur une alimentation coupee, qui
        // peut venir d'un palier de delestage a 0 A ou d'un etat en file publie
        // juste apres la commande.
        if (!first && was_plugged && !is_plugged) SetEnabledUntil(Nullable<uint32_t>());
        m_applied = true;
    }

    /** ChargingEnabledUntil (temps Matter, s depuis 2000) depasse : true une fois, puis efface. */
    bool TakeExpired(uint32_t now_matter_s)
    {
        if (m_enabled_until.IsNull() || now_matter_s < m_enabled_until.Value()) return false;
        SetEnabledUntil(Nullable<uint32_t>());
        return true;
    }

    // --- Commandes (tache CHIP) ---
    Status Disable() override
    {
        if (Dispatch(MATTER_VCMD_EVSE_DISABLE, 0) != ESP_OK) return Status::Busy;
        SetEnabledUntil(Nullable<uint32_t>());
        return Status::Success;
    }

    Status EnableCharging(const Nullable<uint32_t> &until, const int64_t &min_ma, const int64_t &max_ma) override
    {
        (void)min_ma;
        // Courant demande ramene au courant max de l'utilisateur ; la borne
        // l'arrondit a l'ampere et le ramene entre son min et son max.
        int64_t ma = max_ma;
        if (m_user_max > 0 && ma > m_user_max) ma = m_user_max;
        if (ma < m_min) return Status::ConstraintError;     // en dessous du courant min de la borne
        if (Dispatch(MATTER_VCMD_EVSE_ENABLE, (int32_t)(ma / 1000)) != ESP_OK) return Status::Busy;
        SetEnabledUntil(until);
        return Status::Success;
    }

    Status EnableDischarging(const Nullable<uint32_t> &, const int64_t &) override { return Status::UnsupportedCommand; }
    Status StartDiagnostics() override { return Status::UnsupportedCommand; }

    // --- Charging Preferences : creneaux par jour de la semaine (RAM) ---
    // SetTargets remplace les creneaux des jours cites (liste vide : jour
    // efface), les autres jours restent ; l'Instance a deja valide la liste.
    Status SetTargets(const chip::app::DataModel::DecodableList<
                      lixee_evse::Structs::ChargingTargetScheduleStruct::DecodableType> &list) override
    {
        auto it = list.begin();
        while (it.Next()) {
            const auto &sched = it.GetValue();
            uint8_t days = sched.dayOfWeekForSequence.Raw() & 0x7F;
            Target t[lixee_evse::kEvseTargetsMaxTargetsPerDay];
            uint8_t n = 0;
            auto in = sched.chargingTargets.begin();
            while (in.Next() && n < lixee_evse::kEvseTargetsMaxTargetsPerDay) {
                const auto &v = in.GetValue();
                t[n].targetTimeMinutesPastMidnight = v.targetTimeMinutesPastMidnight;
                t[n].targetSoC = v.targetSoC;
                t[n].addedEnergy = v.addedEnergy;
                n++;
            }
            if (in.GetStatus() != CHIP_NO_ERROR) return Status::InvalidCommand;
            for (uint8_t d = 0; d < 7; d++) {
                if (!(days & (1u << d))) continue;
                for (uint8_t k = 0; k < n; k++) m_targets[d][k] = t[k];
                m_target_n[d] = n;
            }
        }
        return it.GetStatus() == CHIP_NO_ERROR ? Status::Success : Status::InvalidCommand;
    }
    Status LoadTargets() override { return Status::Success; }
    Status GetTargets(chip::app::DataModel::List<const lixee_evse::Structs::ChargingTargetScheduleStruct::Type> &out) override
    {
        size_t n = 0;
        for (uint8_t d = 0; d < 7; d++) {
            if (!m_target_n[d]) continue;
            m_sched_out[n].dayOfWeekForSequence =
                chip::BitMask<lixee_evse::TargetDayOfWeekBitmap>(static_cast<uint8_t>(1u << d));
            m_sched_out[n].chargingTargets = chip::app::DataModel::List<const Target>(m_targets[d], m_target_n[d]);
            n++;
        }
        out = chip::app::DataModel::List<const lixee_evse::Structs::ChargingTargetScheduleStruct::Type>(m_sched_out, n);
        return Status::Success;
    }
    Status ClearTargets() override
    {
        memset(m_target_n, 0, sizeof(m_target_n));
        return Status::Success;
    }

    // --- Attributs ---
    lixee_evse::StateEnum GetState() override { return m_state; }
    lixee_evse::SupplyStateEnum GetSupplyState() override { return m_supply; }
    lixee_evse::FaultStateEnum GetFaultState() override { return m_fault; }
    Nullable<uint32_t> GetChargingEnabledUntil() override { return m_enabled_until; }
    Nullable<uint32_t> GetDischargingEnabledUntil() override { return Nullable<uint32_t>(); }
    int64_t GetCircuitCapacity() override { return m_circuit; }
    int64_t GetMinimumChargeCurrent() override { return m_min; }
    int64_t GetMaximumChargeCurrent() override { return m_max; }
    int64_t GetMaximumDischargeCurrent() override { return 0; }
    int64_t GetUserMaximumChargeCurrent() override { return m_user_max; }
    uint32_t GetRandomizationDelayWindow() override { return 0; }
    Nullable<uint32_t> GetNextChargeStartTime() override { return Nullable<uint32_t>(); }
    Nullable<uint32_t> GetNextChargeTargetTime() override { return Nullable<uint32_t>(); }
    Nullable<int64_t> GetNextChargeRequiredEnergy() override { return Nullable<int64_t>(); }
    Nullable<chip::Percent> GetNextChargeTargetSoC() override { return Nullable<chip::Percent>(); }
    Nullable<uint16_t> GetApproximateEVEfficiency() override { return Nullable<uint16_t>(); }
    Nullable<chip::Percent> GetStateOfCharge() override { return Nullable<chip::Percent>(); }
    Nullable<int64_t> GetBatteryCapacity() override { return Nullable<int64_t>(); }
    Nullable<chip::CharSpan> GetVehicleID() override { return Nullable<chip::CharSpan>(); }
    Nullable<uint32_t> GetSessionID() override { return m_session_id; }
    Nullable<uint32_t> GetSessionDuration() override { return m_session_dur; }
    Nullable<int64_t> GetSessionEnergyCharged() override { return m_session_energy; }
    Nullable<int64_t> GetSessionEnergyDischarged() override { return Nullable<int64_t>(); }

    // UserMaximumChargeCurrent (ecriture d'un controleur) : courant max de la
    // borne dans la page Bornes, entre son courant min et son calibre.
    CHIP_ERROR SetUserMaximumChargeCurrent(int64_t ma) override
    {
        if (ma < m_min || ma > m_circuit) return CHIP_IM_GLOBAL_STATUS(ConstraintError);
        if (Dispatch(MATTER_VCMD_EVSE_USER_MAX, (int32_t)(ma / 1000)) != ESP_OK) return CHIP_IM_GLOBAL_STATUS(Busy);
        return CHIP_NO_ERROR;      // la valeur revient avec l'etat de la borne
    }
    CHIP_ERROR SetRandomizationDelayWindow(uint32_t) override { return CHIP_IM_GLOBAL_STATUS(UnsupportedAttribute); }
    CHIP_ERROR SetApproximateEVEfficiency(Nullable<uint16_t>) override { return CHIP_IM_GLOBAL_STATUS(UnsupportedAttribute); }

private:
    using Target = lixee_evse::Structs::ChargingTargetStruct::Type;

    static bool Plugged(lixee_evse::StateEnum s)
    {
        return s == lixee_evse::StateEnum::kPluggedInNoDemand || s == lixee_evse::StateEnum::kPluggedInDemand ||
               s == lixee_evse::StateEnum::kPluggedInCharging || s == lixee_evse::StateEnum::kSessionEnding;
    }

    esp_err_t Dispatch(matter_virtual_cmd_t cmd, int32_t value)
    {
        return matter_bridge_dispatch_virtual_command(mEndpointId, cmd, value, nullptr);
    }

    template <typename T>
    void Set(T &field, const T &value, chip::AttributeId attr, bool force)
    {
        if (!force && field == value) return;
        field = value;
        Report(attr);
    }

    void SetEnabledUntil(const Nullable<uint32_t> &v)
    {
        if (m_enabled_until == v) return;
        m_enabled_until = v;
        Report(lixee_evse::Attributes::ChargingEnabledUntil::Id);
    }

    void Report(chip::AttributeId attr)
    {
        if (mEndpointId != 0 && mEndpointId != chip::kInvalidEndpointId) {
            MatterReportingAttributeChangeCallback(mEndpointId, lixee_evse::Id, attr);
        }
    }

    template <typename E>
    void Log(const E &e)
    {
        chip::EventNumber n;
        if (chip::app::LogEvent(e, mEndpointId, n) != CHIP_NO_ERROR) {
            ChipLogError(Zcl, "EVSE ep %u : evenement 0x%" PRIx32 " non enregistre", mEndpointId, E::GetEventId());
        }
    }

    bool m_applied = false;
    lixee_evse::StateEnum m_state = lixee_evse::StateEnum::kNotPluggedIn;
    lixee_evse::SupplyStateEnum m_supply = lixee_evse::SupplyStateEnum::kDisabled;
    lixee_evse::FaultStateEnum m_fault = lixee_evse::FaultStateEnum::kNoError;
    Nullable<uint32_t> m_enabled_until;
    int64_t m_circuit = 32000, m_min = 6000, m_max = 32000, m_user_max = 32000;
    Nullable<uint32_t> m_session_id, m_session_dur;
    Nullable<int64_t> m_session_energy;
    // Creneaux de charge (bit d de TargetDayOfWeekBitmap : 0 dimanche ... 6 samedi)
    Target m_targets[lixee_evse::kEvseTargetsMaxNumberOfDays][lixee_evse::kEvseTargetsMaxTargetsPerDay];
    uint8_t m_target_n[lixee_evse::kEvseTargetsMaxNumberOfDays] = {};
    lixee_evse::Structs::ChargingTargetScheduleStruct::Type m_sched_out[lixee_evse::kEvseTargetsMaxNumberOfDays];
};

// Energy EVSE Mode : un seul mode, "Manuel" (tag Manual 0x4000, Mode_EVSE.xml).
// Les modes Heures creuses / Solaire viendront avec l'application des creneaux.
class EvseModeDelegate : public lixee_evse_mode::Delegate
{
public:
    static constexpr uint8_t kManual = 0;

    CHIP_ERROR Init() override { return CHIP_NO_ERROR; }

    CHIP_ERROR GetModeLabelByIndex(uint8_t i, chip::MutableCharSpan &label) override
    {
        if (i > 0) return CHIP_ERROR_PROVIDER_LIST_EXHAUSTED;
        return chip::CopyCharSpanToMutableCharSpan(chip::CharSpan::fromCharString("Manuel"), label);
    }

    CHIP_ERROR GetModeValueByIndex(uint8_t i, uint8_t &value) override
    {
        if (i > 0) return CHIP_ERROR_PROVIDER_LIST_EXHAUSTED;
        value = kManual;
        return CHIP_NO_ERROR;
    }

    CHIP_ERROR GetModeTagsByIndex(uint8_t i,
        chip::app::DataModel::List<chip::app::Clusters::detail::Structs::ModeTagStruct::Type> &tags) override
    {
        if (i > 0) return CHIP_ERROR_PROVIDER_LIST_EXHAUSTED;
        if (tags.size() < 1) return CHIP_ERROR_BUFFER_TOO_SMALL;
        tags[0].value = 0x4000;    // Manual
        tags.reduce_size(1);
        return CHIP_NO_ERROR;
    }

    void HandleChangeToMode(uint8_t mode, lixee_evse_mode::Commands::ChangeToModeResponse::Type &response) override
    {
        response.status = static_cast<uint8_t>(mode == kManual ? lixee_evse_mode::StatusCode::kSuccess
                                                               : lixee_evse_mode::StatusCode::kUnsupportedMode);
    }
};
