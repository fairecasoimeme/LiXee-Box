# Appareils IP (Tasmota, Shelly...) : conception

But : piloter et mesurer des appareils WiFi/Ethernet qui ont une **API HTTP locale**, comme les appareils Zigbee et LoRa :
- fiche et page Appareils ;
- règles et groupes d'actions ;
- délestage et thermostats ;
- historique d'énergie et sous-compteurs ;
- MQTT et Matter.

Le module est **générique**, piloté par des templates. Tasmota, Shelly ou ESPHome (avec son serveur web) ne sont que des templates. Aucun nom de produit ne figure dans le code.

Les points **[À VALIDER]** sont résumés au §10.

---

## 1. Principe : un appareil IP ressemble à un appareil LoRa

Le LoRa est déjà intégré sans radio Zigbee :
- une clé de type IEEE ;
- ses valeurs rangées dans `device_data` comme des attributs ZCL ;
- puis le même chemin que le Zigbee (`process_attribute` : règles, historique, MQTT, Matter).

Les appareils IP suivent exactement ce modèle :

```
appareil IP --HTTP GET (relevé)--> composant ip_devices --valeurs ZCL--> process_attribute() (main.cpp)
                                                                         ├─ device_data, règles, historique, MQTT
                                                                         └─ Matter (matter_profile, comme le LoRa)
règle / groupe / délestage / thermostat / Matter / page --commande--> ipdev_send_action() --HTTP GET--> appareil
```

**Les valeurs prennent des attributs ZCL standard**, pour que le reste de la box les reconnaisse sans code particulier :

| Mesure | Cluster / attribut | Reconnu par |
|---|---|---|
| Relais (état) | 0006 / 0000 | Matter OnOff, règles, délestage |
| Puissance active (W) | 0B04 / 050B | Matter, page énergie |
| Tension (V), courant (A) | 0B04 / 0505, 0508 | Matter |
| Énergie (index, Wh) | 0702 / 0000 | historique d'énergie, **sous-compteurs** |
| Température, humidité | 0402 / 0000, 0405 / 0000 | thermostats, Matter |

## 2. Identité

- **Clé `device_data`** : un EUI-64 dérivé de l'adresse MAC de l'appareil, `AA:BB:CC:FF:FE:DD:EE:FF`, selon la conversion standard MAC → EUI-64. Elle est unique et stable si l'appareil change d'IP. La MAC est lue à l'ajout (Tasmota `Status 5`, Shelly `/shelly`).
- **Adresse affichée** : l'IP, et un nom d'hôte si l'appareil en donne un.
- **Liste persistante** : `/littlefs/db/ip_devices.json`, sauvegardée et restaurée comme `db/`. Pour chaque appareil :
  - la clé, l'IP et le port ;
  - le modèle (clé de template) ;
  - les identifiants : rangés comme les autres secrets de la box (clés `pass` et `key`, masquées par le gestionnaire de fichiers), jamais renvoyés par l'API ;
  - l'intervalle de relevé ;
  - la clé de « réveil » (§6) ;
  - l'endpoint Matter.

## 3. Templates

Même format que `data/tp/*.json`, pour que `device_data_load_template()`, la fiche et `matter_profile_build()` fonctionnent tels quels. Des champs `http` s'ajoutent. **[À VALIDER]** Fichier `data/tp/ip.json`, une entrée par modèle, dans le dossier des templates existant.

```jsonc
"Tasmota-Prise": [{
  "http": {
    "poll": ["/cm?cmnd=Status%200"],        // une ou plusieurs URL relevées à chaque tour
    "auth": "tasmota",                        // none | basic | digest | tasmota (?user=&password=)
    "detect": { "url": "/cm?cmnd=Status%200", "has": "StatusSNS.ENERGY" },
    "mac": "StatusNET.Mac"
  },
  "status": [
    { "name": "Etat",      "cluster": "0006", "attribut": 0,    "json": "StatusSTS.POWER", "map": { "ON": 1, "OFF": 0 } },
    { "name": "Puissance", "cluster": "0B04", "attribut": 1291, "json": "StatusSNS.ENERGY.Power",   "unit": "W" },
    { "name": "Tension",   "cluster": "0B04", "attribut": 1285, "json": "StatusSNS.ENERGY.Voltage", "unit": "V" },
    { "name": "Courant",   "cluster": "0B04", "attribut": 1288, "json": "StatusSNS.ENERGY.Current", "scale": 1000, "coefficient": 0.001, "unit": "A" },
    { "name": "Energie",   "cluster": "0702", "attribut": 0,    "json": "StatusSNS.ENERGY.Total",   "scale": 1000, "unit": "Wh" }
  ],
  "action": [
    { "name": "On",     "command": 146, "value": 1, "http": "/cm?cmnd=Power%20On" },
    { "name": "Off",    "command": 146, "value": 0, "http": "/cm?cmnd=Power%20Off" },
    { "name": "Toggle", "command": 146, "value": 2, "http": "/cm?cmnd=Power%20Toggle" }
  ]
}]
```

- **`json`** : chemin dans la réponse, points pour les objets et `[n]` pour les tableaux. `*` sert de joker pour un niveau (`StatusSNS.*.Temperature`, quand le nom du capteur varie : AM2301, DS18B20...).
- **`scale`** : multiplicateur avant rangement, pour garder des entiers comme le ZCL. `coefficient` reste celui de l'affichage, comme dans les templates Zigbee.
- **`offset`** : ajouté à la valeur lue, avant `scale` : rangé = (lu + offset) × scale. Exemple : une température en dixièmes de kelvin (Zendure `hyperTmp`) avec `"offset": -2731` et `"coefficient": 0.1` s'affiche en °C. Une mesure modifiable renvoie à l'appareil rangé / scale − offset.
- **`json_sub`** : second chemin, dont la valeur est soustraite de celle de `json` : rangé = (json − json_sub + offset) × scale. Les deux valeurs doivent être des nombres de la même réponse ; si l'une manque, la mesure garde sa dernière valeur (ou prend `default`). Exemple : la puissance nette d'une batterie Zendure, `"json": "properties.gridInputPower", "json_sub": "properties.outputHomePower"`, est positive quand elle se charge sur le réseau et négative quand elle alimente la maison, soit le signe attendu par Matter (sans `"matter": -1`). Incompatible avec `set` : une différence n'est pas réglable, un modèle personnel qui a les deux est refusé à l'enregistrement.
- **`"type": "time"`** : une heure en texte (`"2026-12-04T08:26"` ISO, ou `"08:26"`) est rangée en minutes depuis minuit et affichée `08:26`. Une durée en secondes avec `"scale": 0.016667` s'affiche de même en heures:minutes. Dans les règles, le seuil se saisit `08:30`.
- **`default`** : valeur de l'appareil prise quand le chemin manque dans une réponse lue (avec `offset` et `scale` appliqués). Sans `default`, une mesure absente garde sa dernière valeur.
- **`map`** : texte → nombre (`"ON"`/`"OFF"`, `true`/`false`).
- **`"matter": 0`** : la valeur n'est jamais exposée au pont Matter. À mettre sur ce qui n'est pas une mesure, comme une prévision (paquet Prévision solaire) : un contrôleur Matter la prendrait pour une puissance ou une énergie réellement mesurées. Un appareil dont aucune valeur ne reste exposée n'est plus ponté au démarrage suivant. Valable aussi dans les templates Zigbee.
- **`"matter": -1`** : la valeur est exposée avec le signe inversé. En Matter, une puissance positive est consommée et une puissance négative est produite. À mettre sur la sortie d'un onduleur ou d'une batterie vers la maison (Zendure `outputHomePower`), positive dans l'appareil et dans la box.
- **Les actions reprennent les numéros de commande des templates Zigbee** (146 = On/Off, comme `16.json`...). Une règle, le délestage ou Matter qui demandent « Off » trouvent donc la même action, et seule l'exécution change (HTTP au lieu de radio).

Templates du premier lot :
- Tasmota relais (1 à 4 voies : `POWER1`...) ;
- Tasmota prise avec mesure ;
- Shelly Gen2 / Plus (`/rpc/Switch.GetStatus?id=0` : `output`, `apower`, `voltage`, `current`, `aenergy.total`) ;
- Shelly Gen1 (`/status`).

## 4. Relevés

- **Une tâche `ipdev`.** Pile interne d'environ 6 Ko, tampon de réponse de 8 Ko en PSRAM. Elle interroge **un appareil à la fois**, avec `esp_http_client`, en HTTP simple sur le réseau local, sans TLS.
- **Intervalle :** 15 s par défaut, réglable par appareil (5 s à 10 min). Après 3 échecs : « injoignable » et attente doublée jusqu'à 5 min, comme le statut D4 du Zigbee.
- **Délai :** 3 s par requête. Un appareil lent ne bloque pas les autres plus de 3 s.
- **Rangement :** une valeur est rangée et propagée (`process_attribute`) quand elle change, et au moins toutes les 5 minutes. On évite ainsi d'inonder MQTT et l'historique, comme les rapports Zigbee.
- **Mémoire :** pas de connexion permanente. Pendant un échange, environ 10 Ko de RAM interne pour lwIP et le client, puis plus rien. La liste des appareils est en PSRAM.

## 5. Commandes

Un point d'entrée : `esp_err_t ipdev_send_action(uint64_t ieee, int command, uint8_t endpoint, int32_t value)`.
- Il cherche dans le template l'action qui a cette commande et cette valeur, puis appelle son URL `http`.
- Juste après la commande, il relève l'appareil pour mettre l'état à jour.

À brancher là où une commande part aujourd'hui vers la radio Zigbee, avant la recherche de l'appareil Zigbee :

| Fichier | Appel aujourd'hui |
|---|---|
| `components/rules/rules_exec.cpp` (`exec_radio_action`) | règles et groupes d'actions |
| `components/delestage/delestage.cpp` | délestage |
| `components/thermostat/thermostat.cpp` | thermostats virtuels (relais de chauffage) |
| `components/matter_bridge/matter_device_manager.cpp` | commandes reçues de Matter |
| `components/webserver/web_zigbee.cpp` | boutons d'action de la fiche |

Il n'y a pas d'ajout dans la table Zigbee (`zigate_devices`). Ce serait plus court, mais la scrutation, les liaisons et la découverte radio essaieraient alors de parler à ces appareils par la radio.

## 6. Réveil (remontée immédiate) : non réalisé

Une route de réveil appelée par l'appareil à chaque changement d'état (Tasmota `WebSend`, « Actions » Shelly) avait été envisagée. Elle n'a pas été réalisée : il n'y a pas de route `/api/ip/wake`. La box relève chaque appareil à son intervalle (15 s par défaut), et aussitôt après une commande ; `POST /api/ip/poll {id}` demande un relevé immédiat.

## 7. Pages

- **Appareils > IP**, à côté de LoRa :
  - liste avec IP, modèle, état, dernier relevé et erreurs ;
  - ajout par IP, avec **détection automatique du modèle** et choix manuel possible ;
  - test de connexion, identifiants, intervalle ;
  - suppression.
- **Appareils :** les appareils IP apparaissent avec la mention « IP », comme le LoRa (`"radio":"ip"` dans `/api/zigbee/devices/full`). Fiche, alias et actions sont communs.
- **Config Énergie → sous-compteurs :** une prise IP avec un index (0702/0000) est proposée, comme un compteur Zigbee.

## 8. API

| Méthode | Route | Rôle |
|---|---|---|
| GET | `/api/ip/devices` | liste et état |
| GET | `/api/ip/models` | modèles connus (choix manuel) |
| GET | `/api/ip/model?key=` | définition d'un modèle (§15) |
| POST | `/api/ip/probe` `{ip, port, user, pass}` | détection : modèle proposé, MAC, nom |
| POST | `/api/ip/add` `{ip, port, model, user, pass, interval}` | ajout |
| POST | `/api/ip/update` `{id, ...}` | modification (identifiants vides : inchangés) |
| POST | `/api/ip/delete` `{id, removeData}` | suppression (et endpoint Matter) |
| POST | `/api/ip/poll` `{id}` | relevé immédiat |
| POST | `/api/ip/enable` `{enabled}` | active ou coupe le module |
| POST, GET | `/api/ip/scan` | recherche sur le réseau local, puis avancement et appareils trouvés |
| POST | `/api/ip/fetch`, `/api/ip/model` | page « Créer un modèle » (§15) |
| GET, POST | `/api/ip/fbx/*` | Freebox (§16) |

Toutes ces routes demandent la session et passent par les contrôles du tunnel. Les routes `POST` font des requêtes HTTP vers le réseau local depuis la box. Via le tunnel, `/api/ip/probe` est donc limitée à des adresses **privées** (RFC 1918), pour que la box ne serve pas à sonder Internet.

## 9. Activation et coût

- **Compilation :** option Kconfig `LIXEE_IP_DEVICES`, activée par défaut. Désactivée, rien n'est compilé.
- **Exécution :** module désactivé par défaut (`modules.ip` dans `/api/system/info`), activé depuis Système > **Modules** (§18) ou la page Appareils > IP. Désactivé, la tâche n'est pas créée et le menu Appareils > IP est masqué.
- **Ressources :** une tâche, environ 10 Ko de RAM interne pendant un échange, environ 1 Ko de PSRAM par appareil. Au plus **32 appareils**.

## 10. Points validés (21/11/2026, priorité aux Shelly)
1. Templates dans `data/tp/ip.json`, au même format que les templates Zigbee, avec des champs `http` (§3), plutôt qu'un dossier à part.
2. Clé = EUI-64 dérivé de la MAC (§2).
3. Pas d'ajout dans la table Zigbee : un point d'entrée `ipdev_send_action()` branché aux 5 endroits du §5.
4. Réveil par `/api/ip/wake` qui ne fait que déclencher un relevé (§6). Abandonné : non réalisé.
5. Premier lot : Tasmota (relais, prise avec mesure, capteurs simples), Shelly Gen2 / Plus et Shelly Gen1. ESPHome plus tard.
6. Module désactivé par défaut, au plus 32 appareils, relevé toutes les 15 s par défaut.

## 11. Découpage proposé
- **Lot 1 :**
  - composant `ip_devices` (liste, tâche de relevé, templates `http`, `process_attribute`) ;
  - routes `/api/ip/*` ;
  - page « Appareils IP » ;
  - apparition dans Appareils ;
  - actions On/Off/Toggle depuis la fiche et les règles.
- **Lot 2 :** délestage, thermostats, Matter, sous-compteurs.
- **Lot 3 :** autres templates (capteurs Tasmota, ESPHome). Le réveil `/api/ip/wake` n'a pas été réalisé (§6).

## 12. État du lot 1 (21/11/2026)

**Fait :**
- **Composant `components/ip_devices`** :
  - option Kconfig `LIXEE_IP_DEVICES` ;
  - liste `db/ip_devices.json` ;
  - tâche `ipdev` : relevés, file des commandes, attente doublée en cas d'échec ;
  - authentification `basic` / `digest` (SHA-256, Shelly Gen2) / `tasmota` ;
  - chemins JSON avec `[n]` et `*` ;
  - détection avec conditions `path` et `gt`.
- **Templates `data/tp/ip.json` :**
  - `Shelly-Gen2-PM`, `Shelly-Gen2`, `Shelly-Gen1-PM`, `Shelly-Gen1` ;
  - `Tasmota-Prise`, `Tasmota-Relais`.
- **Routes `/api/ip/*`** (`web_ipdev.cpp`) : `devices`, `models`, `probe`, `add`, `update`, `delete`, `poll`, `enable`.
- **Page « Appareils IP »** (`page_ipdev.js`, menu Appareils > IP).
- **Page Appareils** : étiquette « IP », pastille « injoignable », fiche, boutons d'action.
- **Commandes** : éditeur de règles et groupes d'actions (listes et exécution `rules_exec.cpp`).

**Testé sur la LiXee-Box Pro** avec un modèle de test qui relève la propre API de la box (Basic) :
- relevés et valeurs dans la fiche ;
- boutons d'action ;
- groupe d'actions ;
- erreurs de détection : adresse publique, rien à l'adresse, appareil non reconnu.

**Pas encore testé sur un vrai Shelly ni sur un Tasmota**, en particulier la détection et l'authentification Digest des Gen2.

**Limites du lot 1 :**
- une seule voie par appareil (`id=0`, `relays[0]`) : pas de Shelly 2PM ni de 2.5 ;
- pas de Matter, délestage, thermostats ni sous-compteurs (lot 2).

## 13. État du lot 2 (24/11/2026)

**Fait :**
- **`ip_devices`** :
  - `ip_devices_has_cluster()` : 0006 relais, 0402 température, 0702 index ;
  - `ip_devices_send_onoff()` et `ip_devices_send_named_action()` ;
  - rappel de suppression ;
  - champs `onoff`, `temperature`, `energy` et `matterEndpoint` dans `/api/ip/devices` ;
  - pile de la tâche passée à 7 Ko, comme celle du LoRa, pour créer un endpoint Matter.
- **Délestage** : une prise IP peut être coupée et remise. La page Config la propose avec les prises Zigbee.
- **Thermostats virtuels** :
  - appareil commandé IP, en marche/arrêt ou par action nommée du template ;
  - sonde IP, fraîche tant que l'âge du dernier relevé est sous le délai de la zone ;
  - les deux sont proposés dans les listes de la zone.
- **Matter** :
  - l'appareil est ponté d'après son template, comme un émetteur LoRa (`matter_device_manager_map_lora_device`) ;
  - endpoint mémorisé dans `ip_devices.json` et repris au démarrage ;
  - créé au premier relevé s'il est ajouté après le démarrage ;
  - retiré à la suppression, remis par la page Matter.
  - Les commandes On/Off d'un contrôleur passent par `matter_device_manager_set_ext_cmd_cb()`, puis `ip_devices_send_action()`.
- **Sous-compteurs** : une prise IP avec un index 0702/0000 est proposée (`/api/energy/submeters/eligible`).
- **Page Config** : les sondes de température IP sont proposées.

**Testé sur la LiXee-Box Pro** avec le modèle de test qui relève la box elle-même. Ses actions ON/OFF appellent `/setThermostatSetpoint`, ce qui laisse une trace visible :
- une zone forcée en marche puis à l'arrêt appelle bien les URL ON et OFF (consigne passée à 21, puis à 17 °C) ;
- l'appareil apparaît dans les sous-compteurs éligibles, les choix des thermostats et la liste du délestage.

**Testé avec un vrai Shelly Pro 3EM** (firmware 1.4.4, profil triphasé, sans authentification) :
- détecté comme « Shelly Pro 3EM (triphasé) » ;
- puissances, tensions, courants et énergies identiques à ce que renvoie le Shelly ;
- proposé en sous-compteur ;
- ponté dans Matter à son premier relevé (endpoint 11), endpoint repris après redémarrage.

**Corrigé pendant ce test :**
- `tpu/ip.json` remplaçait entièrement `tp/ip.json` (un seul modèle personnel faisait perdre tous les autres). Les deux fichiers sont maintenant fusionnés modèle par modèle, comme dans `device_data`.
- Le nom du modèle perdait ses accents dans la fiche (« triphas␣␣ ») : l'UTF-8 est conservé.

**Non testé :**
- l'affichage des valeurs dans un contrôleur Matter (le Pro n'est appairé à aucun contrôleur) ;
- une vraie coupure de délestage, déclenchée seulement par le compteur ;
- un Shelly avec authentification (Digest), le profil monophasé.

**Testé avec une vraie prise Tasmota** (NOUS A1T, ESP8266, Tasmota 16.0.0, sans mot de passe) :
- détectée comme « Tasmota prise avec mesure », MAC et nom lus ;
- état, puissance, tension, courant et énergie identiques à ce que renvoie la prise ;
- ON / OFF depuis la box, état relu aussitôt ;
- pontée dans Matter (endpoint 17).

**Corrigé pendant ce test :** le relevé par `Status 0` (3 Ko) prenait 2,7 à 4,3 s sur cet ESP8266 au signal faible, au-delà du délai HTTP de 3 s : la prise passait injoignable alors que les commandes passaient. Le modèle relève maintenant `Status 10` (mesures) et `Status 11` (état), 0,15 s chacun.

## 14. Appareils sans MAC, actions à valeur, modèles créés par un assistant (28/11/2026)

**Identité par numéro de série.** Certaines API ne donnent pas d'adresse MAC (chargeur go-e). Le modèle déclare alors `"serial": {"url", "path"}` à la place de `"mac"`. La clé de l'appareil est dérivée du SHA-256 de `<fabricant>:<numéro de série>` : 8 octets, premier octet marqué « administré localement » pour ne jamais tomber sur une adresse IEEE réelle. Elle reste stable si l'IP change. La MAC reste prioritaire quand le modèle en donne une. Un numéro de série numérique dans le JSON est accepté.

**Actions à valeur.** Une action dont l'URL contient `{value}` accepte n'importe quelle valeur pour sa commande : la valeur demandée (règle, MCP, fiche) remplace `{value}` (`/api/set?amp={value}`). La valeur du template sert au bouton de la fiche. Convention : commande 500 pour une action à valeur, 501 et suivantes pour les autres actions propres au modèle.

**Modèle go-e Charger** (`go-e-Charger`, API HTTP v2 à activer dans l'application go-e) :
- relevé `/api/status?filter=alw,car,nrg,eto,wh,amp,frc,err,tma,sse,fna` (la réponse complète dépasse 8 Ko) ;
- charge autorisée (0006, `alw`), état du véhicule (`car`), puissance `nrg[11]`, tension `nrg[0]`, courant `nrg[4]`, index `eto` (0702, sous-compteur), énergie de la session `wh`, courant réglé `amp`, forçage `frc`, erreur `err`, température `tma[0]` ;
- ON = `frc=0` (charge autorisée, mode automatique), OFF = `frc=1` (délestage, règles, Matter), « Forcer la charge » = `frc=2`, « Courant de charge » = `amp={value}` (16 A par le bouton).

Testé contre un faux go-e (serveur Python reproduisant l'API) : détection, numéro de série, relevés, ON/OFF, forçage et courant réglé relus. **Pas encore testé sur un vrai chargeur.**

**Outils MCP** (assistant IA, page Système > Assistants IA) :
- lecture : `get_ip_models`, `get_ip_model` (modèle livré ou personnel, sert d'exemple) ;
- droit avancé : `fetch_ip_device_api` (GET d'une adresse du réseau local, 8 Ko au plus), `save_ip_model` (vérifie puis écrit `tpu/ip.json`, recharge les modèles par la tâche `ipdev`), `add_ip_device`.

`save_ip_model` refuse un modèle sans `poll`, sans `detect` ou sans identité (`mac` ou `serial`), une URL de plus de 111 caractères, un chemin JSON de plus de 63, plus de 16 mesures ou 8 actions ; il signale les noms tronqués (49 caractères).

## 15. Page « Créer un modèle » (28/11/2026)

Appareils > IP > Modèles, ou lien « Créer un modèle » (`#ipModel`, `page_ipmodel.js`), pour un appareil qui a une API HTTP en JSON :
1. **Interroger** une URL de l'appareil (`POST /api/ip/fetch {ip, port, path, auth, user, pass}` : corps JSON, taille, durée ; 8 Ko au plus) ;
2. **choisir le rôle** de chaque champ lu : marche/arrêt (avec textes allumé/éteint si la valeur est du texte), puissance, tension, courant, index (Wh ou kWh), température, humidité, autre valeur (unité, décimales), identité (MAC ou numéro de série, une seule), nom, détection. La MAC, le numéro de série et le nom sont proposés d'après le nom du champ ;
3. **commandes** GET (ON, OFF, TOGGLE, action à valeur `{value}`, autres), avec un bouton Tester qui envoie vraiment la commande ;
4. **enregistrer** (`POST /api/ip/model {key, model}` → `tpu/ip.json`, mêmes vérifications que pour l'assistant) et, au choix, ajouter l'appareil. `GET /api/ip/model?key=` relit un modèle.

Un modèle sans mesure ni commande est admis (présence seule : l'appareil répond ou non).

**Corrigé :** une réponse d'erreur sans longueur (404 fermant la connexion) rendait l'appareil « injoignable » dès le premier modèle essayé par la détection. Le code HTTP reçu est maintenant gardé, et la détection essaie les autres modèles.

Testé sur la Pro avec une fausse TV Google TV (`/setup/eureka_info` du Chromecast intégré) : interrogation, rôles proposés, JSON généré, enregistrement, détection automatique du modèle personnel, ajout, état relevé.

## 16. Pilote Freebox (28/11/2026)

Page **Freebox** (`#freebox`, `page_freebox.js`), sans entrée de menu : carte Freebox de Appareils > IP > Config, bouton « Configurer ». Le pilote (`components/ip_devices/fbx.cpp`) parle à l'API locale Freebox OS ; la Freebox et chaque téléphone suivi sont des **appareils IP ordinaires** (modèles `Freebox` et `Freebox-Presence`, `"driver":"freebox"`), donc fiche, règles, délestage, Matter et MCP sans code de plus. Le relevé appelle `fbx_fetch()` au lieu d'un GET HTTP : il rend un JSON synthétique auquel s'appliquent les chemins du modèle. Les actions `fbx:wifi_on`, `fbx:wifi_off`, `fbx:reboot` passent par `fbx_action()`.

**API Freebox OS** (https://dev.freebox.fr/sdk/os/) :
- découverte `GET http://<freebox>/api_version` (`api_base_url`, `api_version`, `uid` = numéro de série → clé, `device_name`) ; c'est aussi la détection du modèle `Freebox` ;
- **HTTPS obligatoire**, chaîne vérifiée contre les deux racines Freebox (`fbx_ca.h`, ECC et RSA, valables jusqu'en 2035), nom du certificat non contrôlé (adresse IP ou `mafreebox.freebox.fr`) ; connexion TLS gardée entre deux requêtes (fermée après 60 s d'inactivité) ; pile de la tâche `ipdev` passée à 9 Ko ;
- autorisation : `POST login/authorize/` → `app_token` + `track_id`, à valider sur l'écran de la Freebox (3 min), suivi par `GET login/authorize/<id>` toutes les 2 s ;
- session : `GET login/` (challenge), `POST login/session/` avec `password = hex(HMAC-SHA1(app_token, challenge))`, en-tête `X-Fbx-App-Auth` ; `auth_required` : session rouverte une fois ; `invalid_token` : accès révoqué, nouvelle autorisation demandée ;
- `connection/`, `wifi/config/` (GET, PUT `{"enabled"}`), `system/`, `system/reboot/`, `lan/browser/pub/` (liste) et `lan/browser/pub/<id>/` (un appareil).

WiFi et redémarrage demandent le droit **Modification des réglages**, accordé par l'utilisateur dans Freebox OS (Paramètres > Gestion des accès > Applications) ; la page le signale. Le WiFi invité n'est pas dans l'API documentée : pas pris en charge.

**Présence** : un appareil suivi est présent s'il est `active` ou `reachable`, ou si sa dernière activité date de moins de *awayMin* (15 min par défaut, réglable) : un téléphone en veille se tait. Clé = EUI-64 de sa MAC. L'appareil Freebox donne aussi « Quelqu'un à la maison » (0406) et le nombre de téléphones présents.

**Configuration** : `/littlefs/config/freebox.json` (`host`, jeton d'application sous la clé `key`, masquée par l'API fichiers, `awayMin`, état de l'autorisation), `enabled`).

**Module optionnel** : la Freebox s'active dans Système > **Modules** (§18) et nécessite Appareils IP. Inactive (défaut, sauf si un jeton existait déjà) : aucun appel à la Freebox, modèles Freebox ignorés par la détection, routes `POST /api/ip/fbx/*` refusées, menu masqué ; les appareils Freebox restent dans la liste mais ne sont plus relevés.

**Routes** (`web_ipdev.cpp`) : `GET /api/ip/fbx/status`, `GET /api/ip/fbx/hosts` ; `POST /api/ip/fbx/setup {host}`, `authorize`, `hosts` (actualisation), `track {ref, mac, name, on}`, `config {awayMin}`, `forget`. Les opérations réseau sont confiées à la tâche `ipdev` (`ip_devices_fbx_op`).

**Testé** sur la Pro contre une fausse Freebox (serveur Python HTTP 80 + HTTPS 443, certificat signé par une autorité de test ajoutée à une version de test du firmware seulement) : découverte, détection, autorisation (attente puis accord), session avec HMAC vérifié, relevés (débits, bande passante, durée, température, WiFi), liste des appareils, suivi de deux téléphones (présent / absent), WiFi OFF puis ON depuis la fiche et par MCP, redémarrage puis réouverture de session, accès révoqué détecté, nouvelle autorisation depuis la page. **Pas encore testé sur une vraie Freebox** (certificat réel, version d'API réelle, écran de validation).

## 17. Valeurs réglables (28/11/2026)

Une mesure d'un modèle devient modifiable avec `"writable": true` et `"set"` : URL avec `{value}`, la valeur de l'appareil (valeur brute rangée / `scale` − `offset`). La fiche affiche alors le champ et le bouton « Écrire » : `POST /api/zigbee/write` reconnaît un appareil IP et passe par `ip_devices_write()` (mise en file, envoi par la tâche `ipdev`, puis relevé). « Lire » relève l'appareil (`/api/zigbee/read`). L'outil MCP `save_ip_model` connaît ces champs ; `save_ip_model` vérifie la longueur de `set`.

Modèle go-e : **courant de charge** (`amp`), **forçage** (`frc` 0 auto, 1 arrêt, 2 marche) et **phases** (`psm` 0 auto, 1 monophasé, 2 triphasé, ajouté au relevé) sont réglables. Testé contre le faux go-e : écritures par la route et par le bouton de la fiche, valeurs relues ; refus d'une mesure non réglable et d'une valeur non numérique.

## 18. Page Système > Modules (28/11/2026)

Page `#configModules` (`page_modules.js`), routes `GET/POST /api/modules` (`components/webserver/web_modules.cpp`). Premier niveau des plugins : on n'active que les modules utiles, un module inactif ne démarre ni tâche ni connexion et ses menus sont masqués (`data-mod` dans `index.html`, d'après `/api/system/info` → `modules`). Les réglages et appareils sont conservés.

- **Matériel détecté** (lecture seule) : Zigbee, LoRa, Ethernet.
- **Modules optionnels** : Matter (appliqué au redémarrage, `"reboot":true` tant que le réglage diffère de celui du démarrage), Appareils IP, Freebox (nécessite Appareils IP : 409 sinon ; couper Appareils IP coupe la Freebox), Assistants IA (MCP), MQTT (rechargé à chaud), notifications push (409 sans adresse de serveur, même règle que la page Web Push).
- `POST /api/modules {"module":"mqtt","on":true}` rend l'état complet et un `message`. Les interrupteurs sont les mêmes réglages que ceux des pages de chaque module.
- Les icônes de la page sont reprises des entrées du menu (mêmes dessins Zigbee, LoRa, Matter, MQTT…). `app.js` masque les menus (classe `d-none`) au lieu de les retirer ; `LixeeApp.refreshModules()` les réapplique après un changement.

Testé sur la Pro : lecture, bascules Freebox / Assistants IA (`/mcp` répond 404 une fois coupé) / MQTT / Matter (drapeau de redémarrage), refus push sans serveur, refus Freebox sans Appareils IP, refus des routes Freebox module coupé, menus masqués selon l'état.

**Mise à jour (28/11/2026, soir) :** la Freebox a quitté cette liste. C'est désormais un paquet livré avec le firmware, installé depuis la section Paquets de la même page (voir `PACKAGES.md`). Ses modèles ont quitté `tp/ip.json`.

## 19. Transport UDP JSON (08/12/2026, v3.5, bêta)

Certains appareils n'ont pas d'API HTTP mais une API locale en **JSON sur UDP** : un datagramme de requête, un datagramme de réponse. Un modèle passe en UDP en déclarant `"udp"` dans son bloc `http` :

```jsonc
"http": {
  "udp": 38899,                          // port de l'appareil ; ou { "port": 30000, "src": true }
  "poll":   ["{\"method\":\"getPilot\",\"params\":{}}"],          // requêtes JSON, plus des URL
  "detect": [{ "url": "{\"method\":\"getPilot\",\"params\":{}}", "path": "result.mac" }],
  "mac":    { "url": "{\"method\":\"getPilot\",\"params\":{}}", "path": "result.mac" }
},
"action": [{ "name": "ON", "command": 146, "value": 1, "udp": "{\"method\":\"setPilot\",\"params\":{\"state\":true}}" }]
```

- **Requêtes** : partout où un modèle HTTP a une URL (`poll`, `detect`, `mac`, `name`, `serial`, `set`, action), un modèle UDP a une requête JSON. Une action accepte la clé `"udp"` (ou `"http"`). `{value}` fonctionne comme en HTTP ; `"min"` / `"max"` sur une action bornent la valeur envoyée (WiZ : luminosité 10 à 100 %).
- **`"src": true`** : la requête part du même port que celui de l'appareil. Certaines Marstek Venus ne répondent qu'à ce port.
- **JSON-RPC** : une requête qui commence par `{"id":N` reçoit un id tiré d'un compteur, et seule la réponse qui porte cet id est retenue. Une réponse en retard d'un échange précédent est ignorée (possible avec un port source fixe).
- **Échange** (`components/ip_devices/udp_json.cpp`) : 500 ms d'attente, 3 envois au plus pour un relevé ou une commande. Seule une réponse venue de l'adresse de l'appareil compte : les autres appareils et les pulsations sont ignorés. **Un échange UDP à la fois pour toute la box** (verrou) : la recherche et les relevés ne se disputent pas un port source fixe.
- **Réponse d'erreur** : en relevé, la réponse est lue telle quelle. Une méthode absente d'un modèle de batterie n'a pas de valeur, mais l'appareil n'est pas marqué injoignable. En commande, une réponse `"error"` sans `"result"` est un refus, qui figure dans le journal.
- **Port** : un appareil UDP prend le port de son modèle. Un port saisi autre que 80 l'emporte (Marstek : port choisi dans l'application).
- **Détection** (`/api/ip/probe`, ajout) : les modèles HTTP d'abord. Les modèles UDP (400 ms × 2 chacun) viennent ensuite, essayés même si le port 80 est fermé.
- **Recherche sur le réseau** : après le balayage du port 80, une phase `udp` diffuse la première requête `detect` de chaque modèle UDP sur son port (deux envois, 1,5 s d'écoute). Les appareils qui répondent sont détectés en UDP seulement, et les hôtes du port 80 en HTTP seulement, donc pas d'attente UDP pour un Shelly.
- **Mémoire** : aucune tâche ni socket gardée. Une socket ne vit que le temps d'un échange. Le tampon d'envoi (400 octets), le compteur et le verrou statique sont en PSRAM (`libip_devices.a` dans `main/psram_bss.lf`). Le tampon de réponse vient du relevé (PSRAM), et celui d'une commande fait 512 octets en PSRAM. La pile de la tâche `ipdev` ne grandit que de 48 octets (action plus longue : `ACT_LEN` 160, pour `ES.SetMode`).
- **Limites du format** : `MAP_MAX` passe à 6 textes (modes Marstek), une action a 159 caractères au plus.

**Modèles livrés (bêta, testés contre `tools/fake_udp_devices.py` seulement)** :

- **`WiZ`** (Philips, Signify), port 38899. Relevé `getPilot` : état (0006), luminosité en % (FF10/23) et niveau 0008 (0 à 254, masqué : curseur de la fiche), blanc en kelvins (FF10/20, réglable), scène (FF10/21, réglable), RSSI. Commandes ON / OFF, luminosité (commande 253 : curseur de la fiche, règles ; Matter ne ponte que la marche / arrêt d'un appareil IP, pas encore la variation), blanc chaud et blanc froid. Le nom vient de `getSystemConfig.moduleName`. Pas de couleur RGB dans ce lot : il faudra une commande de couleur sur la fiche (maquette d'abord). Les firmwares WiZ récents qui exigent des commandes signées (HMAC, `-32602`) ne sont pas pris en charge : leurs relevés marchent, pas leurs commandes.
- **`Marstek-Venus`**, port 30000, port source identique. L'API locale est à activer dans l'application Marstek. Relevés `ES.GetStatus` (niveau, puissance onduleur 0B04, puissance batterie si le firmware la donne, solaire sur Venus D/A, énergies), `Bat.GetStatus` (température, énergie restante), `ES.GetMode` (mode 1 Auto, 2 IA, 3 Manuel, 4 Passif, 5 UPS) et `EM.GetStatus` (puissance du CT). Commandes : modes Auto, IA, UPS, et mode passif à puissance imposée pendant 1 h (`{value}` en W, ±2 500 W ; **sens de la puissance à vérifier sur une vraie batterie**). Découverte : diffusion de `Marstek.GetDevice`. Clé : `wifi_mac`. Spécification : Marstek Device Open API, rév. 3.1.2.

Faux appareils pour les essais : `python tools/fake_udp_devices.py` (`--drop 0.3` pour perdre des datagrammes, `--any-src` pour une Marstek qui répond à tout port).

**Testé sur la Pro (08/12/2026)** contre le simulateur sur le PC : détection manuelle (port 80 laissé par défaut, puis 30000), recherche sur le réseau (les deux trouvés par diffusion, Shelly toujours reconnu en HTTP), ajout, relevés de toutes les mesures (champs absents de la Marstek laissés vides sans erreur), WiZ marche / arrêt, luminosité bornée (5 → 10 %), blanc, valeurs réglables (scène, kelvins), modes Marstek et puissance passive bornée (−3 000 → −2 500 W), id JSON-RPC différent à chaque requête et port source 30000 ; 30 % de datagrammes perdus : appareils toujours en ligne (un relevé Marstek manqué, rattrapé au suivant). Appareils HTTP et paquets inchangés.
