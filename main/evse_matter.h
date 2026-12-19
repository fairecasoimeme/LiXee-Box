#pragma once

// Bornes de recharge OCPP publiees en Energy EVSE Matter (issue #165) - evse_matter.cpp

/** Demarrage, apres matter_bridge_start() : un endpoint Energy EVSE par borne publiee. */
void evse_matter_start(void);

/** Resynchronise les bornes (reglages, appareil retire / remis dans Matter). */
void evse_matter_refresh(void);
