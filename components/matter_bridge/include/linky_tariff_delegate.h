#pragma once

// ============================================================================
// Delegate pour le cluster standard CommodityTariff (0x0700) sur l'EP Linky
// (issue #140), limite pour l'instant a l'abonnement HC/HP (famille
// tarifaire 1 : energy_tariff_is_hchp()).
//
// A la difference de LinkyPriceDelegate (CommodityPrice), simple placeholder,
// ce Delegate porte lui-meme le stockage des attributs du calendrier
// tarifaire (TariffInfo, TariffUnit, StartDate, DayEntries, DayPatterns,
// CalendarPeriods, TariffComponents, TariffPeriods -- classes
// CTC_BaseDataClass de CommodityTariffAttrsDataMgmt.h). Le pont les met a
// jour via GetMgmtObj(...).SetNewValueFromVoid()/UpdateBegin()/UpdateFinish()
// (voir matter_bridge_report_tariff_calendar()), ce qui ne declenche ni le
// reporting Matter ni le recalcul des attributs courants (CurrentDay,
// CurrentDayEntry...) : ca ne passe que par Delegate::mTariffDataUpdatedCb,
// jamais appele par le SDK lui-meme et protected sur la classe de base.
// CommitUpdate() est donc la seule facon pour le pont d'y acceder, une fois
// le lot d'attributs ecrit.
// ============================================================================

#include <app/clusters/commodity-tariff-server/commodity-tariff-server.h>

class LinkyTariffDelegate : public chip::app::Clusters::CommodityTariff::Delegate
{
public:
    LinkyTariffDelegate() = default;

    void CommitUpdate(const chip::AttributeId *ids, size_t count)
    {
        if (mTariffDataUpdatedCb) mTariffDataUpdatedCb(false, ids, count);
    }
};
