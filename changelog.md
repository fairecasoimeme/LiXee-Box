# Changelog

## v3.6

### Sécurité
- **Assistants IA (MCP) : mot de passe obligatoire** : le serveur MCP ne s'active plus sur une box sans mot de passe HTTP, en local comme via le tunnel (page Assistants IA et Système › Modules). Sans mot de passe, la page d'autorisation OAuth donnait un accès sans identifiant, qu'une page web piégée pouvait obtenir par rebinding DNS. Un serveur activé avant la v3.6 sur une box sans mot de passe refuse les appels (badge « Bloqué ») jusqu'à ce qu'un mot de passe soit défini
- **Webhooks et notifications push : redirections refusées** : une règle webhook ou le serveur Web Push qui répond par une redirection (3xx) n'est plus suivi. La box renvoyait les en-têtes (jeton Authorization, identifiants Basic) et le corps à l'hôte de destination, éventuellement en http ; le serveur Web Push restait même détourné pour les envois suivants. Le code 3xx s'affiche comme résultat : l'adresse est à corriger
- **Appareils IP : adresse strictement locale** : IPv4 privée, nom simple sans point ou nom finissant par .local (lettres, chiffres, tirets). Avant, « .local » n'importe où suffisait (« shelly.local.exemple.fr », « exemple.fr/.local ») et les identifiants de l'appareil partaient vers Internet. localhost est refusé
- **Assistants IA, droit lecture ou commande** : l'URL et le corps des webhooks des règles et des scènes sont masqués (hôte seul), comme l'étaient déjà les en-têtes ; ils portent souvent une clé (IFTTT, webhook Home Assistant, bot Telegram, ntfy). Le début des réponses (webhook_results) est réservé au droit avancé. La page d'autorisation ne pré-coche plus « Avancé » d'après le lien de l'application
- **Sauvegarde complète par le tunnel** : l'archive (.tar) se crée mais ne se télécharge plus depuis le tunnel ; elle contient les mots de passe, la clé WiFi et le jeton du tunnel, qu'une session volée permettait de récupérer. Téléchargement depuis le réseau local seulement
- **Réinitialisation de secours** (3 démarrages rapides) : seules les coupures d'alimentation comptent ; une boucle de plantage ne retire plus la sécurité HTTP
- **Journal des assistants IA** : un en-tête Authorization refusé n'y laisse plus que son type (Bearer, Basic), plus le début de sa valeur
- **Webhooks** : la valeur d'une variable {var:} ne peut plus passer d'un envoi à un autre lancé en même temps (bouton Tester et groupe d'actions)

### Matter
- **Capteurs d'ouverture et de fuite figés** : depuis la v3.2 (esp-matter 1.5), l'état d'un capteur d'ouverture ou de fuite (Boolean State) ne changeait plus côté Matter : la mise à jour était refusée (« Failed to set attribute value… err: 262 » dans le journal) et les contrôleurs restaient sur la valeur par défaut (contact ouvert, pas de fuite). L'état passe maintenant par le cluster de la pile Matter, avec l'événement StateChange à chaque changement.
- **Intensité carbone locale et production locale (#154, PR #155 de lboue)** : le cluster Electrical Grid Conditions publie LocalGenerationAvailable (vrai si le Linky est en standard producteur ou si un compteur de production est configuré, null sinon) et une intensité carbone locale Low quand le surplus solaire est injecté. Un contrôleur peut écrire LocalGenerationAvailable : la valeur est gardée en NVS ; écrire null revient à la détection automatique
- **Intensité carbone sur l'endpoint du ZLinky (#162)** : avec un ZLinky, le cluster Electrical Grid Conditions est porté par l'endpoint du compteur, à côté du prix et du calendrier tarifaire, et le paquet n'a plus son propre endpoint. Avec plusieurs ZLinky, c'est le compteur principal. Choix fait au démarrage : redémarrer la box si le paquet est installé ensuite. Sans ZLinky, rien ne change
- **Calendrier tarifaire et bascule déplacée (#181)** : quand un horaire HC/HP appris manque (horaire décalé, pas encore confirmé), le calendrier garde les derniers horaires valides et les prix restent à jour ; avant, toute mise à jour était refusée
- **Bornes de recharge en Energy EVSE (#165)** : une borne OCPP dont l'option « Publier aussi comme borne de recharge Matter » est cochée (page Bornes, cochée par défaut) a un second appareil Matter, une borne de recharge (Energy EVSE, avec mesure de puissance et d'énergie ; la puissance apparente est estimée : tension × courant × phases, ou puissance active si la borne n'envoie pas la tension), à côté de la prise marche/arrêt qui ne change pas (Alexa ne connaît pas les bornes). État du véhicule, alimentation, défaut, session (durée, énergie), calibre et courants min/max ; un contrôleur peut autoriser la charge (EnableCharging, avec une échéance éventuelle), la suspendre sans finir la session (Disable) et régler le courant max ; les créneaux de charge (Charging Preferences) sont acceptés et gardés jusqu'au redémarrage, pas encore appliqués. Le délestage reste prioritaire. Home Assistant et chip-tool ; Apple Maison et Google Home non confirmés
- **ZLinky conforme à la spec (#167, PR #168 de lboue)** : le prix, le calendrier tarifaire et l'intensité carbone passent sur un endpoint enfant du compteur (Electrical Energy Tariff), un seul type d'appareil principal par endpoint. Home Assistant recrée une fois les entités prix, tarif et intensité carbone ; puissance et énergie ne bougent pas
- **Intensité carbone sans ZLinky conforme à la spec (#171)** : l'endpoint du paquet Intensité carbone seul (Electrical Energy Tariff) porte aussi le cluster CommodityPrice, exigé par ce type d'appareil. Sans ZLinky, la période tarifaire en cours est inconnue : le prix courant reste vide (null), et un contrôleur peut afficher une entité prix sans valeur
- **Calendrier tarifaire figé après minuit UTC (#176)** : la période en cours (CurrentDay, CurrentDayEntry, CurrentTariffComponents) ne changeait plus dès le lendemain de la publication du calendrier, et un contrôleur pouvait afficher Heures Creuses en Heures Pleines. Le calendrier est maintenant publié sans date de début (StartDate = 0) et vaut tous les jours ; NextDay est renseigné
- **Bascules HC/HP périmées au démarrage (#187)** : après un redémarrage, la première publication du calendrier tarifaire reprenait les bascules qui n'ont plus été vues depuis plus de 2 jours, et les gardait si le nombre de bascules valides était impair. Elle attend maintenant que le jour soit connu, une minute au plus
- **Identifiants du calendrier tarifaire (#180)** : TariffComponentID, DayEntryID et DayPatternID dépendent maintenant du contenu (prix, horaires) et changent avec lui ; avant, les mêmes numéros étaient réutilisés et un contrôleur pouvait garder un ancien prix. En HC/HP, Commodity Metering reprend les mêmes identifiants pour les index HC et HP
- **Heures HC/HP apprises plus stables** : une bascule vue une ou deux minutes plus tôt ou plus tard ne déplace plus l'heure apprise ; avant, le calendrier tarifaire et ses identifiants pouvaient changer presque chaque jour. Un écart de 3 minutes ou plus est toujours pris en compte

### Zigbee
- **NodOn SEM-4-1-00 (#34)** : le modèle livré lit l'index d'énergie (0702) avec le bon coefficient (×10, en Wh) ; la consommation n'est plus 10 fois trop faible. Un modèle personnalisé du même nom (tpu/) reste prioritaire : le supprimer pour revenir au modèle livré
- **Puissance divisée par 256 en MQTT (#182)** : la puissance instantanée (0702/0x0400) des NodOn SIN-4-FP-21, et de tout appareil qui l'envoie sur 24 bits, est juste en MQTT. L'interface, l'API, l'historique et Matter n'étaient pas touchés
- **Sirènes (#190)** : modèle générique des sirènes Zigbee (Device ID 0x0403, ex. HEIMAN `WarningDevice-EF-3.0`) : batterie, tension de la batterie et actions Alarme (30 s), Alarme courte (5 s), Flash (30 s) et Arret, utilisables dans la fiche, les règles, les scènes et MQTT. La fiche demande une confirmation avant de faire sonner la sirène. Ces actions passent par une nouvelle commande de modèle, 410 (Start Warning, cluster IAS WD)

### Bornes OCPP
- **Borne refusée** : refuser une borne en attente coupe aussitôt sa connexion. Avant, elle restait ouverte sans réponse jusqu'à ce que la borne se déconnecte
- **Courant et circuit** (Régler, dans la page Bornes) : calibre du disjoncteur de la borne, courant min et max. Le curseur, les règles et les assistants IA restent entre le min et le max (6 et 32 A par défaut) ; 0 A (pause) reste possible
- **Délestage pendant une pause** : un palier de délestage ne dépasse plus la limite réglée sur la borne. Avant, une charge en pause (0 A) reprenait au courant du palier (6 A par exemple), car le profil de délestage l'emporte sur la limite ; il est recalculé dès que la limite change
- **Compilation avec ESP-IDF 5.5.5 (#205)** : les bornes s'enregistrent de nouveau dans un firmware compilé avec cette version (le projet reste en 5.5.2)

### Règles et groupes d'actions
- **Valeur d'une action (#191)** : la consigne des climatiseurs (NodOn IRB-4-1-00, en °C) et le niveau en % (ampoules WiZ, variateurs) se choisissent dans la règle ou le groupe d'actions, et le résumé de la règle les affiche. Avant, la valeur du modèle partait toujours (21 °C, 50 %…), même quand un niveau était saisi. Une règle enregistrée sans valeur garde celle du modèle
- **Comparer à une variable (#195)** : la valeur d'une condition peut être une variable virtuelle, `{var:Nom}` (conditions Appareil, Énergie et Variable), proposée dans le champ « Valeur ». Une variable remplie avec `{value}` est comparée telle qu'affichée, unité comprise. Si la variable n'existe pas, la condition est fausse et l'éditeur refuse d'enregistrer
- **Régler un thermostat (#193)** : nouvelle action « Thermostat » dans les règles et les groupes d'actions : consigne de 5 à 30 °C (ou `{var:Nom}`), mode Auto, Marche ou Arrêt, hors-gel. Pendant le hors-gel, une nouvelle consigne ne l'interrompt pas : elle s'applique à sa sortie. Les assistants IA (MCP) créent aussi cette action (`save_rule`, `save_scene`), avec les mêmes contrôles que l'éditeur
- **Consigne envoyée à la clim par un thermostat virtuel (#193)** : dans une zone, les actions « Consigne chaud » et « Consigne froid » (NodOn IRB-4-1-00) ont leur température, et HEAT et COOL une consigne facultative, envoyée 2 secondes après le mode. Avant, 21 °C (ou 25 °C) partait toujours, sans être affiché. Avec une consigne en Action Arrêt, la clim reste allumée au repos ; la vignette indique si la zone chauffe ou non, et la page prévient si cette action ne convient pas à une clim réversible
- **Mode puis consigne d'une clim** : dans une règle ou un groupe d'actions, une consigne placée juste après HEAT ou COOL n'est plus remplacée 2 secondes plus tard par l'ancienne
- **Mémoire interne mieux utilisée** : le routeur solaire, les bornes OCPP et le délestage n'occupent plus de mémoire interne tant qu'ils ne servent pas, soit environ 13 Ko libérés quand les trois sont inutilisés. De même, les tâches Matter des bornes de recharge et des groupes d'actions ou variables publiés ne sont créées qu'au premier élément à publier (#203), soit environ 10 Ko de plus
- **Champ « Valeur » d'une condition Appareil** : plus large dans l'éditeur de règles
- **Écrire un attribut (#191)** : la valeur s'affiche telle qu'elle a été saisie ; 23 devenait 22.999999 après l'enregistrement. La valeur envoyée à l'appareil était déjà juste
- **Notifications (#197)** : quand plusieurs conditions d'une règle portent sur la même donnée (« Tarif en cours » comparé à plusieurs périodes, par exemple), sa valeur n'est plus répétée à la fin du message
- **Conditions sur une valeur décimale** : une valeur exactement égale au seuil (21,5 °C par exemple) est bien vue comme égale ; avant, l'arrondi du coefficient pouvait rendre fausses les conditions =, ≥ et ≤
- **Volets Shelly** : la position choisie dans une règle est bien envoyée ; la box envoyait toujours 0 %

### Assistants IA
- **Sous-compteurs et totaux** : les descriptions de `get_energy_now` et `get_energy_history` précisent que les HC et HP de l'historique sont donnés hors sous-compteurs, et que les totaux du jour, du mois et de l'année les comprennent déjà ; avant, un assistant pouvait croire à un double comptage

### Interface
- **Messages en bas à droite** : la confirmation après Enregistrer (et les erreurs) s'affiche dans un cadre fixe en bas à droite, fermable, 5 s (10 s pour une erreur) ; avant, elle s'affichait en haut de la page, hors écran après Enregistrer en bas d'une longue page
- **Couleurs des jours rouges Tempo (#202)** : HP Rouge est plus foncé, pour bien le distinguer de HC Rouge dans les graphiques, la répartition et le bandeau du tarif. La courbe de température passe du rouge au violet, car elle avait la même couleur que HP Rouge
- **Tableau de bord en triphasé (#198)** : la puissance estimée en W est celle de toute l'installation ; elle s'affiche maintenant au-dessus des jauges, « Total des 3 phases (estimé) », et non plus sous la jauge de la phase 1. L'aide de la carte l'explique. Rien ne change en monophasé
- **Configuration illisible** : si la lecture d'une configuration échoue (Config Énergie, générale, MQTT, Sécurité), Enregistrer reste désactivé et une alerte propose « Réessayer ». Avant, le formulaire restait vide et Enregistrer écrasait la vraie configuration par les valeurs par défaut
- **Redémarrer** (Système, Outils, réinitialisation Matter) : la page attend la box et se recharge d'elle-même dès qu'elle répond
- **Fiches appareils** (Synthèse, Zigbee, LoRa, IP) : valeurs dans la police de l'interface, Marche / Arrêt au lieu de 01 / 00, virgule décimale, mots plus coupés en deux ; « Tension de la batterie » distinguée de « Batterie »
- **Chauffe-eau** : pages alignées sur celles du thermostat (titres, boutons, barre d'enregistrement)
- **Mode sombre** : chauffe-eau, thermostat (jauge, boutons), couleur « HP Blanc » Tempo (noire, invisible), badges, pastille météo, historique (calendrier, courbe de comparaison), tuiles Outils et textes gris suivent le thème
- **Harmonisation** : boutons de ligne en contour, barres Enregistrer de taille normale (routeur, délestage, éditeur de règle), zones sensibles encadrées (réinitialisation Matter, effacement de l'historique), listes vides en phrase grise
- **Accessibilité** : chaque champ est relié à son libellé (lecteurs d'écran, clic sur le libellé), contrastes des badges jaunes et cyan, boutons icône nommés, fenêtres d'aide annoncées comme boîtes de dialogue
- **Textes** : termes anglais traduits (Rechercher, Puce, Mémoire libre, Ko, Jeton, Minuterie, Découverte MQTT…), « Vu » partout dans les notifications, chemins de menu exacts, aide Énergie conforme à l'écran (budget en violet, projection en vue Mois) ; confirmation avant de nettoyer la table de la ZiGate et de supprimer une notification

## v3.5

### Sécurité
- **Changement du mot de passe HTTP** : un appareil resté sur l'ancien mot de passe (LiXee-Assist, widget, autre navigateur) ne bloque plus les connexions par le tunnel. Pendant 24 h, l'ancien mot de passe est refusé avec le message « Ce mot de passe a été changé : saisissez le nouveau » sans compter dans le frein des essais ; avant, ses reconnexions en boucle déclenchaient jusqu'à 10 min d'attente pour tout le tunnel, bon mot de passe compris. La page Sécurité prévient que les autres appareils connectés sont déconnectés
- **Identifiant et mot de passe de 49 caractères au plus** : un mot de passe plus long était tronqué sans message, et plus personne ne pouvait se connecter ; il est maintenant refusé
- **Noms locaux sans mot de passe (#147)** : en plus de l'adresse IP, d'un nom sans point et de .local, la box accepte les suffixes réservés aux réseaux privés (.home, .lan, .internal, .localdomain, .home.arpa) ; un vrai nom de domaine (reverse proxy) demande toujours un mot de passe

### Prises
- **Sonoff S60ZBTPF** : la box demandait les rapports de puissance et de courant avec un mauvais type de donnée (uint48 au lieu de int16 / uint16), que la prise refuse ; types corrigés, ainsi que celui de l'état marche / arrêt. La puissance est une puissance active (W) et non apparente (MQTT, Matter) ; le courant est en A (unité de 0,01 A, vérifiée sur une prise réelle : 650 pour 6,5 A) au lieu de mA. L'index de consommation reste à 0 : sur une prise réelle (firmware 2.1.3), un radiateur de 1,5 kW allumé 4 min n'a rien ajouté à l'index, ni au cluster 0702 ni aux compteurs Sonoff (FC11). Le modèle la rangeait chez Innr dans le README. Pour une prise déjà appairée : « Reconfigurer » dans sa fiche
- **Minuterie et protections** (fiche d'une prise) : arrêt automatique X minutes après l'allumage (relancé à chaque allumage), rallumage automatique X minutes après l'extinction (redémarrer une box internet…), protection de puissance (coupe au-delà d'un seuil en W tenu quelques secondes, notification en option, pas de rallumage automatique ensuite, même après un redémarrage de la box) et, pour une prise Zigbee qui le gère, « Au retour du courant » (StartUpOnOff : dernier état, éteinte, allumée). Une prise coupée par un palier de délestage n'est pas rallumée par la minuterie tant que le délestage la garde. Géré par la box pour les prises Zigbee, Tuya et IP, sans écrire de règle ; la tuile de la page Synthèse affiche « Arrêt dans 12 min » avec l'icône Minuterie. Route `/api/plugguard`, fichier `config/plugguard.json`. Chaque changement est enregistré tout de suite, sans bouton « Enregistrer » (#148) : une case dès le clic, un nombre en quittant le champ ou avec Entrée ; « ✓ Enregistré » s'affiche à côté du réglage, une valeur hors bornes est refusée sur place

### Appareils IP
- **WiZ (#148, retours de geogiraux)** : luminosité, niveau (0 à 254) et température de blanc réglables par curseur dans la fiche (mesure du modèle avec `"jauge": "slider"` et ses bornes) ; la scène 0 (blanc) s'écrit aussi : elle ramène l'ampoule au blanc neutre (commande `set0` du modèle, l'ampoule refusant `sceneId` 0) ; curseurs plus contrastés, « Température (2200-6500 K) », curseur d'action limité aux bornes du modèle (`min` / `max` de l'action, 10 à 100 % pour la luminosité). Minuterie et protections : textes valables pour une ampoule comme pour une prise
- **Transport UDP JSON** (bêta) : les appareils IP qui ont une API locale en JSON sur UDP se décrivent par un modèle, comme les appareils HTTP. La recherche sur le réseau les trouve par diffusion. Aucune tâche ni connexion permanente, mémoire en PSRAM
- **Ampoules WiZ** (Philips) : marche / arrêt, luminosité, blanc en kelvins, scène ; utilisables dans les règles et les groupes d'actions, marche / arrêt dans Matter (bêta, à confirmer sur une vraie ampoule)
- **Batteries Marstek Venus** (API locale à activer dans l'application) : niveau, puissances, énergies, température, mode, puissance du CT ; modes Auto, IA, UPS et passif à puissance imposée (bêta, à confirmer sur une vraie batterie)
- **Recherche sur le réseau** : les appareils WiFi en économie d'énergie (prise Tasmota) qui répondent lentement ne sont plus manqués (attente de 500 ms au lieu de 300 ms par adresse)

### Énergie
- **Carte de dépassement** (page Énergie) : la ligne rouge « Dépassement de puissance souscrite » devient une carte qui dit ce qui se passe. Orange tant que le compteur signale un dépassement sans risque immédiat (puissance appelée, abonnement, jauge « Avant coupure » du filtre du compteur) ; rouge « Coupure imminente » à 90 % du seuil, avec le délai avant coupure si rien ne change (même calcul que le compteur), la phase en cause en triphasé, le délestage (en cours, paliers appliqués, palier suivant) ou une invitation à le configurer, et les 4 appareils qui consomment le plus avec un bouton Éteindre (prises Zigbee et IP) ou Arrêter la charge (bornes OCPP). Une notification « Coupure imminente » est envoyée une fois en entrant dans cet état. `overload` dans `/api/energy/summary`, routes `/api/energy/overload` et `/api/energy/overload/off`
- **Alertes** : les alertes urgentes en cours (coupure imminente, eau qui coule depuis 3 heures) s'affichent dans un bandeau sous le menu, sur toutes les pages et tous les navigateurs ouverts, tant que la situation dure (`urgent` dans `/api/notifications/stats`) ; sur le tableau de bord Énergie, la coupure reste montrée par sa carte. Les autres alertes des 6 dernières heures (couleur du lendemain, consommation inhabituelle...) passent de la page Économies au tableau de bord Énergie, sous la carte de dépassement (`/api/energy/advice?part=alerts`). Les bandeaux des commandes (`/getAlert`) ne changent pas
- **Notifications vues** : la page Notifications s'ouvre sur les non lues ; « Vu » retire la ligne sans la supprimer, et « Toutes » garde l'historique. Sur le tableau de bord Énergie, chaque alerte a un bouton « Vu » ; une alerte vue ou supprimée, ici ou dans la page Notifications, disparaît aussitôt au lieu de rester jusqu'à 6 heures. Une alerte calculée (hier, couleur du lendemain) est masquée jusqu'au lendemain. Un danger en cours (coupure imminente, eau qui coule) reste affiché tant qu'il dure. Routes `/api/notifications?unread=1` et `/api/notifications/alert-seen`
- **Marge avant coupure** (page Économies, ex-« Risque de coupure ») : même pourcentage que la carte de dépassement (filtre de coupure du Linky) au lieu de la moyenne d'une minute, qui annonçait « le disjoncteur risque de sauter » dès 90 % de l'abonnement alors que le compteur ne coupait pas ; barres par phase en triphasé. L'alerte calculée « Vous approchez de votre puissance maximale » devient « Coupure imminente », sur le même filtre. MQTT `advice/cut_risk` suit le même calcul
- **Appareil supprimé retiré des prises suivies** : supprimer un appareil (Zigbee, IP ou LoRa) le retire aussi de la liste des prises de la frise marche / arrêt ; avant, son identifiant restait dans la configuration
- **Heures de bascule HC/HP apprises** : une bascule n'est retenue qu'après avoir été vue deux jours différents, et seulement si elle a été revue dans les 2 derniers jours ; elle est oubliée après 7 jours sans être revue. Avant, chaque changement d'index était gardé pour toujours (8 au plus) : une bascule parasite restait indéfiniment dans le « prochain changement » et dans le calendrier tarifaire Matter (#142). Après la mise à jour, les anciennes bascules sont à reconfirmer : elles réapparaissent dès qu'on les revoit
- **Risque de coupure stable** : la barre ne change plus de calcul d'un relevé à l'autre. Quand la moyenne sur une minute manque un instant, la dernière est gardée 3 min, et la phase la plus chargée est toujours indiquée en triphasé
- **Historique triphasé, charge par phase** : la moyenne sur une minute d'une phase est la puissance apparente moyenne répartie selon les dernières intensités, et le filtre de coupure par phase suit chaque puissance apparente reçue. Avant, un pic de quelques secondes tombé à l'arrivée des intensités comptait pour une minute entière dans les deux. Les jours mesurés avant ne jugent plus l'abonnement (ils restent affichés comme ancien calcul) : le jugement repart sur 14 jours
- **Comparaison des tarifs** : le verdict dit qu'il juge sur un an, d'après les jours relevés ; quand une autre option est la moins chère sur ces jours, il l'écrit aussi, et le tableau de la période la met en vert (`cheapestPeriod` dans `/api/energy/advice`)
- **Consommation de fond** (page Historique, vue Heure) : même définition que le talon du graphe, l'heure complète la plus faible de chaque jour, à n'importe quelle heure (heures de production et heure en cours exclues), moyennée sur les jours affichés ; sur un jour, le sous-titre donne cette heure (« Plus faible heure : 14 h – 15 h »). Avant, seule la nuit (0 h – 6 h) comptait, souvent chargée par le ballon ou le chauffage en heures creuses, et les jours de changement d'heure étaient décalés
- **Pics par phase** : `subscription.phases` de `/api/energy/advice` donne toujours les trois phases, `"va": null` pour une phase sans pic mesuré (elle était omise). En historique triphasé, `/api/power/summary` ajoute un bloc `diag` : âge et nombre des PAPP et intensités reçues, état du filtre de coupure de chaque phase, valeurs du jour, pour diagnostiquer à distance des pics par phase absents ou trop bas

### Règles
- **Variables virtuelles** (Config › Variables) : interrupteur, nombre (min, max, pas, unité), liste de choix, texte ou bouton, gardés par la box (valeur conservée au redémarrage en option). Les règles s'en servent comme déclencheur (mode `var`), condition et action (« Modifier une variable » : fixer, activer, basculer, +/−, appuyer), aussi dans les groupes d'actions, et `{var:Nom}` dans les textes. Carte « Variables » sur la page Synthèse ; publication Matter (interrupteur, bouton) et MQTT (Home Assistant : appareil « LiXee-Box Variables », switch / number / select / text / button, modifiables depuis HA) ; outils MCP `list_variables` et `set_variable`. 32 variables au plus
- **Scènes gérées par l'IA (MCP)** : outils `save_scene` (créer ou remplacer une scène : actions appareil, notification, webhook, LED ; couleur ; publication Matter), `delete_scene` et `enable_scene`. Noms uniques, 8 scènes et 10 actions au plus ; l'icône et l'identité Matter restent gérées par la box ; en-têtes de webhook masqués comme dans les règles. Ces outils se présentent sous le nom « groupes d'actions », celui de la box ; ils demandent le droit **avancé**, et un assistant qui ne l'a pas le dit maintenant au lieu de répondre que la box ne sait pas faire
- **Action « Requête HTTP (webhook) »** : une règle ou un groupe d'actions peut appeler une URL quelconque (Home Assistant, ntfy, Jeedom, n8n...), en GET, POST, PUT, PATCH ou DELETE, HTTP ou HTTPS, avec en-têtes et corps. Les variables (`{rule}`, `{value}`, `{device}`... et la nouvelle `{ts}`) sont encodées dans l'URL et échappées dans un corps JSON. Modèles pré-remplis et bouton Tester dans l'éditeur ; envoi en tâche de fond (PSRAM) ; en-têtes masqués pour l'IA. Routes `/api/rules/webhook-test` et `/api/rules/webhooks`. Côté IA (MCP) : outils `test_webhook` et `webhook_results`, et une règle relue avec ses en-têtes masqués peut être modifiée puis renvoyée telle quelle (la box garde les en-têtes de l'action de même méthode et URL)
- **Émetteurs LoRa dans l'éditeur de règles** : le ZLinky LoRa (et ZiPulses LoRa) se choisit maintenant comme déclencheur, dans les conditions et comme source d'une valeur dynamique. Ses relevés déclenchaient déjà les règles, mais l'éditeur ne listait que les appareils Zigbee et IP

### Zigbee
- **Carte du réseau (#163)** : quand la ZiGate ne renvoie pas sa propre table de voisinage, le coordinateur reste en gris avec « non fournie par la clé » au lieu du rouge ; la carte est construite avec les tables des routeurs. Le rouge reste réservé aux routeurs qui ne répondent pas. « Nettoyer la table de la ZiGate » sans réponse dit maintenant que le firmware de la ZiGate (ex. 3.A0) n'a pas cette commande et qu'il faut le 3.24 ou plus récent, au lieu de « pas de réponse »
- **Réseau muet (#156)** : quand la clé répond toujours mais que plus aucun appareil n'est entendu depuis 10 min, alors que les envois vers au moins deux appareils entendus dans les dernières 24 h échouent, la box le signale (notification, carte Clé radio de la page Modules, bandeau du ZLinky). Sur la LiXee-Box Pro, la clé est redémarrée ; sur la ZiWiFi32, il faut couper l'alimentation de la box. Avant, seule une clé qui ne répondait plus du tout était détectée (`deaf`, `deviceRxAgo`, `sendFails` dans `/api/zigbee/coordinator`)
- **Dernières trames gardées** : quand la clé est déclarée muette ou le réseau muet, les 80 dernières lignes de la console des trames sont enregistrées en flash et restent lisibles après le redémarrage (`/api/zigbee/console?saved=1`), pour retrouver ce qui a précédé la panne. Un redémarrage de la box pendant la panne ne les écrase pas
- **Suppression d'un routeur (#157)** : la box envoie maintenant la demande de départ à l'appareil lui-même (Mgmt_Leave), en plus de l'ancienne commande. Un routeur (relais Aqara T2, prise, compteur sur secteur) l'ignorait et restait sur le réseau jusqu'à sa réinitialisation à la main
- **Journal de debug** : le fichier du jour plein (20 Ko) est gardé sous `debug_JJ_prec.log` au lieu d'être effacé. Un message répété faisait disparaître ce qui précédait une panne (#156)
- **ZLinky : puissance injectée CCAIN et index 9 et 10** : CCAIN et CCAIN-1 étaient lus à un mauvais numéro d'attribut et restaient vides en Zigbee ; EASF09 affichait l'index 8 et EASF10 l'index 9. Après la mise à jour, cliquer sur Reconfigurer dans la fiche du ZLinky pour recevoir CCAIN et l'index 10. CCAIN arrive tout seul à partir du firmware ZLinky v17. Dans Home Assistant (MQTT), les entités CCAIN et CCAIN-1 sont recréées sous un nouvel identifiant. L'index 10 compte aussi dans la consommation minimale de la journée
- **Contacteur Legrand (412171)** : ON et OFF marchent toujours. En mode heures creuses, le contacteur les refusait : le chauffe-eau, les règles, le délestage, le routeur solaire et Matter ne le pilotaient pas. La box le passe maintenant en mode commandé avant la commande ; AUTO le remet sur le contact heures creuses du compteur. Les boutons AUTO et FORCE ON étaient inversés : vérifier les règles qui utilisent l'un des deux. L'état marche / arrêt est juste dans les deux modes, le mode est affiché en clair, et la ligne Consommation est retirée (ce contacteur n'a pas de compteur d'énergie)

### Matter
- **Correctif : plantage vers 90 s après le démarrage** : avec un ZLinky en HC/HP, la resynchronisation horaire du calendrier tarifaire (CommodityTariff, #140) suivait un pointeur que le SDK Matter n'initialise pas tant qu'aucun calendrier n'est publié. Selon le contenu de la mémoire, la box redémarrait en boucle au premier tour de minute (souvent juste après une mise à jour), jusqu'à ce que Matter soit sauté. La resynchronisation n'a plus lieu qu'après la publication d'un calendrier
- **Correctif : commandes du calendrier tarifaire depuis un contrôleur** (GetDayEntry, GetTariffComponent) : avant la publication du calendrier (abonnement Base, Tempo, EJP, ou juste après le démarrage), elles suivaient le même pointeur non initialisé ; elles répondent maintenant « échec » proprement. Une fois le calendrier publié, elles débordaient presque la pile de la tâche Matter (8 Ko, plantage observé) : pile portée à 12 Ko. Testé avec chip-tool sur la lixee-box de test
- **Correctif : box introuvable par les contrôleurs après un redémarrage en Ethernet** : la pile Matter ne relance ses annonces mDNS (`_matter._tcp`) que sur un changement d'adresse WiFi ; en Ethernet, l'annonce du démarrage n'aboutissait pas, et la box ne répondait plus aux recherches de ses contrôleurs tant qu'une fenêtre d'appairage n'était pas ouverte (plus de 6 min sans réponse mesurées). Les annonces sont maintenant republiées une fois le mDNS de la box prêt et à chaque nouvelle adresse Ethernet : réponse dès 27 s après le démarrage, en IPv4 et en IPv6
- **Diagnostic des plantages** : la tâche, la raison et la pile d'appels du dernier plantage sont gardées en mémoire RTC et rendues par `/api/system/info` (`lastPanic`) au démarrage suivant
- **Retrait d'un contrôleur précis** (#149) : Passerelle → Matter liste les contrôleurs associés (Apple Maison, Google Home, Home Assistant…, avec le nom qu'ils ont donné à la box et la mémoire occupée) et permet d'en retirer un seul, sans réinitialiser Matter. Une jauge indique s'il reste de la place pour un contrôleur de plus (environ 77 entrées NVS). Routes `/api/matter/fabrics` et `/api/matter/fabrics/remove`. Sans place, la fenêtre d'appairage ne s'ouvre plus (message explicite), et celle ouverte depuis un contrôleur déjà associé est refermée aussitôt : l'appairage échouait sinon à la toute fin

### Réseau et interface
- **Mode sombre, aides (#146)** : fenêtres d'aide lisibles (cases des listes dans un encadré jaune, titre et texte)
- **Nom sur le réseau en WiFi** : la box envoie maintenant son nom `LIXEEBOX-XXXX` au DHCP en WiFi, comme en Ethernet. Avant, elle envoyait `LiXee-MatterBridge`, le même pour toutes les box, et le nom `LIXEEBOX-XXXX.home` de la box internet ne répondait pas (#147)
- **Cloche des notifications** : infobulle « Notifications » au survol (le libellé n'est affiché que dans le menu mobile) (#147)
- **Pages de réglages harmonisées** : MQTT, WebPush, Sécurité HTTP, Config générale, Horloge, Réseau et Tunnel suivent la présentation de Config Énergie : état en badge à côté du titre, sections titrées dans une carte, une seule barre d'enregistrement en bas. Les boutons Enregistrer sont bleus partout (ils étaient jaunes, verts, grands ou en contour selon la page). Aucun réglage ni aucune API ne change
- **Pages Appareils harmonisées** (Zigbee, LoRa, IP) : onglets sous le titre au lieu de la colonne de gros boutons, Ajouter en bouton normal à côté du titre. Les boutons des fiches gardent leur couleur, en contour, et sont alignés d'une fiche à l'autre (fiches de même hauteur dans une rangée). Config Zigbee passe en français et en sections, « Effacer le réseau Zigbee » dans une zone sensible en bas. La fiche d'un appareil a un fil d'Ariane et son nom en titre
- **Autres pages harmonisées** : Règles, Groupes d'actions, Outils, Thermostats, Historique, Tableau de bord énergétique, Assistants IA, Mise à jour, Sauvegarde et OTA ont les mêmes titres, marges et largeurs. Les actions de la page sont à droite du titre en taille normale (les boutons de Règles étaient étirés par leur icône), les listes vides sont une phrase grise, les boutons de ligne des groupes et des thermostats gardent leur couleur en contour, et les libellés d'Outils passent en français
- **Mode sombre** (#146) : Config générale → Interface, thème Automatique (suit le téléphone ou l'ordinateur, par défaut), Clair ou Sombre. Réglage propre à chaque navigateur, appliqué tout de suite et posé avant l'affichage (pas d'éclair blanc). Logo en version claire pour fond sombre, jauges et camembert avec textes clairs, graphiques et légendes en gris clair, lignes colorées des tableaux teintées. Les couleurs écrites en dur suivent maintenant le thème. La page de connexion et les pages d'autorisation des assistants IA suivent le même thème

## v3.4

### Énergie
- **Vérifier ma facture** (page Économies) : index du compteur à minuit au début et à la fin de la période, comparés cadran par cadran aux index saisis de la facture, puis consommation et montants ligne à ligne (consommation, accise, abonnement et CTA au prorata, HT, TVA, TTC) avec l'écart de chaque ligne ; une période dont un jour n'a pas de relevé est refusée
- **Index de minuit** : chaque nuit, l'archive fige l'index de chaque cadran, comme l'index quotidien d'Enedis
- **Jour de relevé** (Config Énergie) : le mois en cours de la page Économies, le budget et le coût du mois des règles suivent le cycle de facturation
- **Prix saisis HT ou TTC** (Config Énergie) avec le taux de TVA : en HT, la box ajoute la TVA au kWh, à l'abonnement, à l'accise et à la CTA partout où elle calcule un coût ; avertissement quand l'abonnement n'est pas saisi
- **Degrés-jours (DJU)** : températures Open-Meteo à la position de la box (ou d'une sonde), part du chauffage dans la consommation, et verdict du mois (écart dû à la météo ou aux habitudes) avec graphe en cascade et aide « Qu'est-ce que le DJU ? »
- **Page Économies en trois onglets** : En ce moment, Consommation, Contrat et facture ; alertes au-dessus, pastille sur un onglet fermé qui a un conseil
- **Délestage par paliers** (Config → Délestage) : prises, bornes de recharge OCPP, routeur solaire et thermostats coupés palier par palier ; déclenchement sur le filtre de coupure du Linky (1,3 × l'abonnement), sur le signal du compteur ou sur la moyenne d'une minute ; journal et bilan du mois
- **Abonnement** jugé sur le filtre du Linky (SMAXSN ou calcul de la box)
- **Frises marche / arrêt des prises** (Zigbee et IP) sous le graphique de puissance, le graphe d'usage et dans la page Historique : minutes sur 48 h, heures sur 31 jours
- **Config Énergie refondue** en 6 onglets (Électricité, Production, Gaz, Eau, Sous-compteurs, Graphiques) ; les prix affichés suivent le contrat lu sur le Linky avec leur nom (Heures creuses, Tempo bleu…)
- **Budget mensuel** saisi dans Config Énergie → Facture et budget, avec un lien depuis la ligne Budget des graphes, le tableau de bord, Notifications et Économies ([#137](https://github.com/fairecasoimeme/LiXee-Box/issues/137))
- **Sous-compteurs** : catégorie (chauffage, eau chaude, électroménager…) ([PR #117](https://github.com/fairecasoimeme/LiXee-Box/pull/117)) ; nom, catégorie et couleur modifiables sur la ligne
- **Sondes de température IP** (paquet Météo, Shelly…) dans les graphes d'usage et l'historique, nommées comme leur fiche
- **Export CSV du graphe d'usage** complété des températures, de la présence et des prises, comme l'export de la page Historique
- **Triphasé en TIC historique** : la PAPP n'est répartie sur les phases qu'à l'arrivée des nouvelles intensités (un pic ne prend plus l'ancien prorata)
- **Graphique de puissance avec injection** : les aires partent de zéro au lieu du bas de l'axe ([#131](https://github.com/fairecasoimeme/LiXee-Box/issues/131))
- **Notifications** : page refondue en onglets (un interrupteur et une explication par alerte) ; la consommation anormale donne l'écart réel, la moyenne des 7 jours et le seuil ([#123](https://github.com/fairecasoimeme/LiXee-Box/issues/123)) ; l'alerte gel accepte les appareils IP qui mesurent une température

### Bêta
- **Routeur solaire** (**bêta**, Config → Routeur solaire) : prises et relais Zigbee (Tuya compris) ou IP allumés sur le surplus du Linky, par priorité, avec durées minimales, plage horaire et objectif journalier complété en heures creuses ; le délestage reste prioritaire. Une borne go-e peut charger sur le surplus (la box lui envoie la puissance réseau toutes les 5 s). Bandeau sur le tableau de bord
- **Passerelle OCPP 1.6J** (**bêta**, Passerelle → Bornes OCPP) : la box sert de serveur central aux bornes de recharge de toutes marques ; une nouvelle borne attend votre approbation, puis devient un appareil (mesures, démarrage / arrêt, limite de courant) utilisable dans les règles, le délestage et Matter. Le mot de passe OCPP est facultatif : sans lui, la page le signale, car un autre appareil du réseau local pourrait se présenter sous l'identifiant d'une borne déconnectée (une borne connectée ne peut plus être remplacée que depuis sa propre adresse). Coupée avec le module Appareils IP

### Appareils IP
- **Nouveau module Appareils IP** (HTTP) : appareils Shelly, Tasmota et autres pilotés par des modèles, utilisables dans les règles, les groupes d'actions, le délestage, les thermostats (commande et sonde), les sous-compteurs et le pont Matter
- **Page Appareils → IP** au dessin des pages Zigbee et LoRa : fiches avec valeurs en direct, commandes et MQTT Discover ; recherche sur le réseau local avec ajout en un clic ([#127](https://github.com/fairecasoimeme/LiXee-Box/issues/127))
- **Modèles livrés** : Shelly Pro 3EM (triphasé), prise Tasmota (avec facteur de puissance), borne go-e Charger, volets Shelly Plus / Pro 2PM, 2PM Gen3 et 2.5 en mode volet (ouvrir, fermer, stop, position)
- **Créer un modèle** : page d'exploration de l'API de l'appareil ; mesures réglables, actions à valeur, identité par numéro de série, décalage (`offset`) ([#139](https://github.com/fairecasoimeme/LiXee-Box/issues/139)), valeur par défaut, heures (`type: time`), variables de date et d'heure ; modèles rechargés dès l'écriture d'un fichier `tp/` ou `tpu/` ([#128](https://github.com/fairecasoimeme/LiXee-Box/issues/128))
- **Freebox** : débits, WiFi, redémarrage et présence des téléphones (Appareils → IP → Config) ; température des Freebox récentes ([#132](https://github.com/fairecasoimeme/LiXee-Box/issues/132)) ; nom du serveur TLS envoyé et vérifié ([#129](https://github.com/fairecasoimeme/LiXee-Box/issues/129))
- **Services Internet** : modèles HTTPS avec jeton OAuth2 ou identifiants, respect du quota du service (EcoWatt : une requête par 15 min), données ouvertes relevées dès l'installation

### Paquets
- **Catalogue signé** (Système → Modules) : installation et mise à jour de paquets vérifiés, ou depuis un fichier ; réglages et clés jamais renvoyés par la box ; un paquet installé depuis un fichier peut être remplacé par sa version vérifiée en gardant ses appareils, leur historique et leur endpoint Matter
- **Paquets** : Météo, EcoWatt (RTE), Qualité de l'air, Intensité carbone, Prévision solaire, Zendure ; la Freebox devient un paquet livré avec le firmware. Icône du paquet sur ses appareils, lien « Données : … » vers la source quand elle l'exige
- **Sécurité des paquets** : hôtes Internet publics seulement, permission de commande respectée, retour à une version plus ancienne refusé, secret enregistré réservé aux mêmes destinations

### Règles
- **Action « Écrire un attribut »** : attribut Zigbee (standard ou constructeur), DP Tuya ou valeur réglable d'un appareil IP
- **Condition Soleil** : lever ou coucher du soleil ± décalage en minutes, calculés par la box sans Internet à partir de sa position (Système → Horloge, reprise possible du paquet Météo)
- **Condition « Appareil »** (et non plus « Appareil Zigbee ») : la liste comprend les appareils IP

### Thermostats
- **Type d'installation** (convecteur, plancher chauffant PAC, clim réversible PAC air-air) et bouton « Pré-remplir » des réglages TPI ; avertissement contre la coupure d'une clim par une prise ([#81](https://github.com/fairecasoimeme/LiXee-Box/issues/81), [PR #118](https://github.com/fairecasoimeme/LiXee-Box/pull/118))
- **Consigne d'absence** par zone (option, chauffage et froid) et **délai avant absence** réglable, avec un capteur de présence ([#61](https://github.com/fairecasoimeme/LiXee-Box/issues/61), [PR #62](https://github.com/fairecasoimeme/LiXee-Box/pull/62))
- **Capteur de présence** toujours proposé dans la liste après un redémarrage ([#72](https://github.com/fairecasoimeme/LiXee-Box/issues/72), [PR #136](https://github.com/fairecasoimeme/LiXee-Box/pull/136))

### Pont Matter
- **Appareils multi-voies** : un endpoint ponté par voie (deux relais de l'Aqara T2, deux sondes…), jusqu'à 8 voies ([#120](https://github.com/fairecasoimeme/LiXee-Box/issues/120))
- **Appareils IP pontés** : mesures, On/Off et volets commandés depuis les contrôleurs ; listés sur la page Matter
- **Prévision solaire retirée du pont** : clé `"matter": 0` des templates pour ce qui n'est pas une mesure ([#141](https://github.com/fairecasoimeme/LiXee-Box/issues/141))
- **Thermostat virtuel** : présence et consignes d'absence (feature OCC) ([#61](https://github.com/fairecasoimeme/LiXee-Box/issues/61), [PR #62](https://github.com/fairecasoimeme/LiXee-Box/pull/62)) ; jusqu'à 3 presets personnalisés par zone créés depuis un contrôleur, listés sur la fiche de zone ([#80](https://github.com/fairecasoimeme/LiXee-Box/issues/80), [PR #83](https://github.com/fairecasoimeme/LiXee-Box/pull/83))
- **Facteur de puissance** publié quand l'appareil le fournit ([PR #116](https://github.com/fairecasoimeme/LiXee-Box/pull/116))
- **Compteurs triphasés** : puissance active totale, et tension / courant de la première phase alimentée (un compteur sur la seule phase C n'affiche plus « Inconnu »)
- **Intensité carbone** du réseau publiée (cluster Electrical Grid Conditions) ([#134](https://github.com/fairecasoimeme/LiXee-Box/issues/134))
- **Capteur de qualité de l'air** : PM2.5, PM10, NO2, ozone et indice de qualité
- Page Matter : « Appareils pontés » au lieu de « Appareils bridés » ([#126](https://github.com/fairecasoimeme/LiXee-Box/issues/126))

### Zigbee
- **Appareils à plusieurs endpoints** : chaque endpoint et ses clusters sont enregistrés et gardés aux redémarrages, commandes et lectures envoyées à l'endpoint qui porte le cluster ; le template générique n'invente plus d'humidité ni de pile ([#56](https://github.com/fairecasoimeme/LiXee-Box/issues/56), [#72](https://github.com/fairecasoimeme/LiXee-Box/issues/72))
- **Redécouvrir un appareil** resté en Device ID 0000 : bouton sur la fiche, et redécouverte automatique d'un appareil jamais décrit ([PR #100](https://github.com/fairecasoimeme/LiXee-Box/pull/100))
- **Carte du réseau** : onglet Réseau de la page Zigbee, tables de voisinage du coordinateur et des routeurs
- **ZiGate muette détectée** ([#125](https://github.com/fairecasoimeme/LiXee-Box/issues/125)) : redémarrage matériel du module radio sur la LiXee-Box Pro, notification (débrancher, rebrancher) sur la ZiWiFi32 ; le bandeau du ZLinky indique si la clé Zigbee est en cause
- **Bandeaux discrets** : un appareil qui revient garde ses réglages sans reconfiguration ; étapes de configuration et erreurs affichées seulement pendant un appairage ou après une commande ; bandeaux effacés au bout de 30 s
- **Mesure invalide** (sonde absente) affichée « - » au lieu de -327,68 °C, ni publiée ni convertie
- **Commande de niveau** (0 à 100 %) : curseur sur la fiche et valeur dans l'éditeur de règles
- **ZLinky** : lectures périodiques réparées quand un ancien firmware avait enregistré des clusters erronés
- **Nouveau template** : compteur Tuya SDM02V1 (TS0601 / _TZE284_78ioiaml) ([#101](https://github.com/fairecasoimeme/LiXee-Box/issues/101), [PR #121](https://github.com/fairecasoimeme/LiXee-Box/pull/121))
- **Icônes** : capteurs de présence SONOFF et Aqara FP1, icônes par défaut des capteurs de luminosité et de température / humidité ; icône de la technologie pour un appareil sans image ([#122](https://github.com/fairecasoimeme/LiXee-Box/issues/122))

### Interface
- **Nouveaux menus** : Énergie, Appareils (Synthèse, Zigbee, LoRa, IP), Passerelle (MQTT, WebPush, Matter, Bornes OCPP), Config, Système
- **Système → Modules** : activer seulement ce qui sert (Matter, Appareils IP, Freebox, Assistants IA, MQTT, Web Push…) ; un module inactif ne démarre pas et ses menus sont masqués. État du système : nombre de modules actifs
- **Icône du menu** devant le titre de chaque page ; titres et libellés alignés sur les menus
- **Affichage** : cases à cocher et interrupteurs remis à leur forme, plus de défilement horizontal sur les pages Appareils, textes longs gardés dans les fiches IP, page Matter lisible sur petit écran (interrupteur « Dans Matter » en premier), carte Eau ou Gaz sans données sans grand cadre vide
- **IP fixe** : en décochant DHCP, adresse, masque, passerelle et DNS en cours préremplis ([#133](https://github.com/fairecasoimeme/LiXee-Box/issues/133))

### Assistants IA
- **Serveur MCP** (Système → Assistants IA) : Claude, ChatGPT, Mistral Vibe… lisent et commandent la box (appareils, énergie, règles, modèles IP, délestage, routeur solaire, bornes de recharge) ; jeton révocable en local, OAuth par le tunnel ; aide d'installation pour chaque assistant
- **Modules et paquets** : l'assistant liste les modules et installe un paquet du catalogue, jamais un paquet qui demande une clé

### Sécurité
- **Réseau local** : plus de CORS ouvert à toute origine, requêtes venues d'un autre site refusées, protection contre le rebinding DNS sans mot de passe (accès par IP, nom sans point ou .local), essais du mot de passe HTTP freinés
- **Modèles IP** limités à un chemin local de l'appareil (les identifiants ne peuvent plus partir vers un autre serveur) ; découverte Zigbee plafonnée à 16 endpoints par appareil

### Système
- **Mémoire interne** : environ 30 Ko de RAM interne libérés ; diagnostic par `GET /api/system/memory`

## v3.3

### Énergie
- **Page Économies** (menu Mesures) : météo de l'électricité (tarif en cours et prochain changement), coût de l'instant, consommation de fond, budget du mois, alertes et comparaison Base / Heures creuses / Tempo au tarif réglementé, avec graphiques (24 h, jours du mois, pics mensuels). Calculs faits par la box (`GET /api/energy/advice`)
- **Page Historique** (Mesures → Énergie → Historique) : archive datée sur 13 mois, heure par heure, jour, semaine, mois ou année ; calendrier, période libre, kWh / €, comparaison avec la période ou l'année précédente, export CSV
- **Températures sur le graphe d'usage** : 1 à 4 sondes Zigbee à choisir dans Config Énergie → Température
- **Gaz en kWh** : coefficient de conversion m³ → kWh de la facture ; le gaz compté en énergie s'empile avec l'électricité dans le tableau de bord et l'historique
- **Tarif en cours** : l'index vient de NTARF, relu juste après chaque changement de libellé du ZLinky ; le prix suit le bon index pour toute offre, quel que soit le libellé du fournisseur ([#104](https://github.com/fairecasoimeme/LiXee-Box/issues/104))
- **Triphasé en TIC historique** : la puissance de chaque phase est la PAPP répartie au prorata des intensités, la somme des phases vaut la PAPP
- **Puissance apparente temps réel** en aires empilées ; la première barre des graphes glissants n'est plus vide
- **Répartition** : les noms des compteurs ne sont plus tronqués sur une carte étroite ([#70](https://github.com/fairecasoimeme/LiXee-Box/issues/70))
- **Config Énergie** : aide sous les champs Accise et CTA ([#114](https://github.com/fairecasoimeme/LiXee-Box/issues/114))
- **Compteurs Tuya EF00** : index d'énergie aussi remonté en 0x0702, ils deviennent éligibles aux sous-compteurs et à l'historique ([#112](https://github.com/fairecasoimeme/LiXee-Box/issues/112), [PR #113](https://github.com/fairecasoimeme/LiXee-Box/pull/113))
- **Templates ZLinky** : l'index 6 s'appelle BBRHPJR / EASF06 (et non BBRHPJB)

### Pont Matter
- **NVS saturée avec plusieurs contrôleurs** : une reprise de session par contrôleur au lieu de trois, abonnements non enregistrés (les contrôleurs se réabonnent seuls après un redémarrage), purge des anciennes données au démarrage. Diagnostic détaillé par `GET /api/system/nvs` ([#107](https://github.com/fairecasoimeme/LiXee-Box/issues/107))
- **Prix du kWh en cours** publié sur l'endpoint du ZLinky (cluster standard Commodity Price) ([#67](https://github.com/fairecasoimeme/LiXee-Box/issues/67), [PR #79](https://github.com/fairecasoimeme/LiXee-Box/pull/79))
- **Numéro de série** : l'adresse MAC de la box, au lieu de TEST_SN ([#92](https://github.com/fairecasoimeme/LiXee-Box/issues/92))
- **Thermostat virtuel** : zone sans capteur exposée sans température locale (feature LTNE) ([#109](https://github.com/fairecasoimeme/LiXee-Box/issues/109), [PR #110](https://github.com/fairecasoimeme/LiXee-Box/pull/110)) ; attribut RemoteSensing ([#78](https://github.com/fairecasoimeme/LiXee-Box/issues/78), [PR #87](https://github.com/fairecasoimeme/LiXee-Box/pull/87)) ; l'identifiant d'une zone supprimée n'est plus réutilisé
- **Capteurs de présence** : technologie (PIR, ultrasons, radar) lue dans le template ([#96](https://github.com/fairecasoimeme/LiXee-Box/issues/96), [#97](https://github.com/fairecasoimeme/LiXee-Box/issues/97), [PR #97](https://github.com/fairecasoimeme/LiXee-Box/pull/97)) ; un capteur sans template ne fait plus redémarrer la box en boucle et sa présence remonte ([#74](https://github.com/fairecasoimeme/LiXee-Box/issues/74), [#75](https://github.com/fairecasoimeme/LiXee-Box/issues/75))
- **UniqueID** des appareils pontés correctement renseigné ([#71](https://github.com/fairecasoimeme/LiXee-Box/issues/71))

### Zigbee
- **Nouveaux templates** : compteur Tuya Zemismart SPM01V2 (TS0601) ([PR #95](https://github.com/fairecasoimeme/LiXee-Box/pull/95)), capteur de présence SONOFF SNZB-06P24 ([PR #77](https://github.com/fairecasoimeme/LiXee-Box/pull/77)) ; SNZB-06P : éclairement corrigé ([#99](https://github.com/fairecasoimeme/LiXee-Box/issues/99))
- **Templates personnels** (`tpu/`) prioritaires sur les templates livrés, et conservés lors des mises à jour ([#84](https://github.com/fairecasoimeme/LiXee-Box/issues/84))
- **Erreur de paquet** : le bandeau donne la cause en clair (pas d'accusé, pas de route, canal occupé, appareil en veille…) ([#102](https://github.com/fairecasoimeme/LiXee-Box/issues/102))
- **Table des appareils fantômes** de la ZiGate 3.24 lue correctement
- **Dernière activité** des appareils conservée aux redémarrages
- **Page coordinateur** plus explicite : « Redémarrer la ZiGate (module radio Zigbee) » ([#86](https://github.com/fairecasoimeme/LiXee-Box/issues/86))
- **Thermostats** : un identifiant non numérique n'écrase plus la zone 0 ([#98](https://github.com/fairecasoimeme/LiXee-Box/issues/98))

### LoRa
- **Assistant d'appairage** : cause de l'échec et conseil adapté ; fenêtre portée à 40 s
- **État radio des émetteurs** (trames, RSSI, SNR, dernière activité) conservé aux redémarrages
- **Chien de garde de la réception** adapté aux émetteurs qui ne parlent que sur événement (ZiPulses) : plus de réarmement toutes les 15 s

### Sécurité
- **Tunnel** : contrôle de l'origine des requêtes (une page d'un autre sous-domaine lixee-box.fr ne peut plus agir sur la box), protection contre l'intégration dans une autre page, cookie `__Host-`, connexion freinée après des échecs (un attaquant sur Internet ne bloque plus l'accès local), mot de passe HTTP d'au moins 8 caractères pour activer le tunnel
- **Bluetooth** : une box déjà configurée dont le WiFi ne répond plus n'ouvre plus le provisionnement Bluetooth d'elle-même ; il s'ouvre par la remise à zéro (3 branchements) ou, sur la LiXee-Box Pro, par un appui long sur le bouton

### Mises à jour
- **Bouton de mise à jour** : « Réinstaller » si la version publiée est déjà installée, « Rétrograder » si la version installée est plus récente
- Journal de débogage : messages WiFi complets, moins de bruit

### Build
- Ethernet SPI W5500 dans `sdkconfig.defaults` ([#90](https://github.com/fairecasoimeme/LiXee-Box/issues/90))

## v3.2

### MQTT
- **Connexion chiffrée (TLS)** : au choix, autorités publiques reconnues (Amazon MQ par exemple) ou certificat d'une autorité privée importé depuis la page MQTT. Port 8883 par défaut en TLS
- **TLS mutuel** : authentification par certificat client et clé privée (en un ou deux fichiers), vérifiés avant enregistrement ; la clé n'est jamais renvoyée par l'interface. Protocole **ALPN** facultatif (`x-amzn-mqtt-ca` pour AWS IoT Core sur le port 443)
- **Dernière erreur de connexion** affichée sous le statut de la page MQTT : certificat refusé, négociation TLS impossible, identifiant refusé, broker injoignable, nom introuvable
- **Linky producteur** : SINSTS / PAPP valait 0 pendant l'injection ; la puissance publiée est désormais calculée (−U × I), comme sur la page Énergie ([#35](https://github.com/fairecasoimeme/LiXee-Box/issues/35))

### Pont Matter
- **Matter 1.5.1** (esp-matter 1.5.1)
- **ZLinky** publié comme compteur électrique (Electrical Utility Meter), avec l'identification du compteur (ADSC, puissance souscrite, TIC standard ou historique) et ses index EASF01 à EASF10 en kWh. Ces deux clusters sont encore provisoires dans Matter 1.5
- **Thermostat virtuel** : presets **Confort** et **Hors-gel** pilotables depuis Home Assistant (Apple Maison ne les gère pas) ([#51](https://github.com/fairecasoimeme/LiXee-Box/issues/51), [PR #53](https://github.com/fairecasoimeme/LiXee-Box/pull/53))
- **Fabricant et modèle** d'un appareil Zigbee complétés dans Matter quand ils arrivent après sa publication ([PR #64](https://github.com/fairecasoimeme/LiXee-Box/pull/64))
- **Plus de redémarrage en boucle** si Matter ne démarre pas (NVS pleine par exemple) : la box continue sans Matter et la page Matter en affiche la cause. Après 3 plantages au démarrage, Matter est sauté. Le Factory Reset Matter fonctionne aussi pile arrêtée et conserve le code d'appairage
- Un compteur ajouté à chaud n'initialise plus deux fois sa mesure de puissance

### Énergie
- **Prix du tarif en cours** déduit du libellé du tarif (FF66/16), comme le bandeau : en mode standard, le prix restait celui du tarif précédent, voire figé
- **Tarif non identifié** (« --- » juste après le démarrage) : plus de prix du kWh affiché ni utilisé par les règles « Prix du kWh en cours » et « Tarif en cours » ([#60](https://github.com/fairecasoimeme/LiXee-Box/issues/60))
- **Plusieurs ZLinky** (Zigbee ou LoRa) : choix du compteur affiché sur le tableau de bord. Le ZLinky de Config Énergie reste le principal (sous-compteurs, production, courbe 24 h, règles, MQTT) ([#43](https://github.com/fairecasoimeme/LiXee-Box/issues/43))
- **Historique triphasé** : la puissance souscrite vaut ISOUSC × 200 × 3 ; les jauges par phase étaient limitées au tiers et le délestage surestimait la charge
- **Config Énergie** : effacement de l'historique de consommation et de la courbe 24 h, configuration conservée
- **Outils → Historique** : un fichier supprimé n'est plus recréé avec son ancien contenu par la sauvegarde suivante
- **ZLinky en mode standard** : plus de valeurs perdues au-delà de 24 attributs dans le cluster 0xFF66 (STGE, NTARF…)

### Heure
- **Heure NTP filtrée** : une date antérieure au firmware (serveur qui vient de redémarrer) est refusée et redemandée chaque minute ([#65](https://github.com/fairecasoimeme/LiXee-Box/issues/65))
- Sans heure fiable, l'historique d'énergie est mis en pause au lieu d'enregistrer à une date fausse ; bandeau sur le graphique de puissance
- **Config horloge** : origine de l'heure (NTP, manuelle, approximative), dernière synchronisation et dernière heure NTP refusée

### Zigbee
- **SONOFF MINI-ZB1GP (MINI PM)** : puissance (négative en injection), tension, intensité, énergie du jour, énergie injectée et index total (historique, sous-compteur, Matter)
- Template d'un appareil retrouvé par son **nom de modèle** quand son identifiant n'est pas connu
- **Poll list reprise d'une LiXee-Box 2.x** : clusters mal relus (attributs du ZLinky comme OPTARIF ou LinkyMode jamais rafraîchis), complétée par les lectures du template (puissance souscrite) ([#49](https://github.com/fairecasoimeme/LiXee-Box/issues/49)) ; jusqu'à 64 lectures par appareil
- **LED de la ZiGate** : l'état ON / OFF choisi dans Config Zigbee est conservé aux redémarrages
- Bouton « Autoriser l'appairage (60 s) » retiré de la carte Réseau Zigbee (doublon de l'assistant d'appairage)
- Les valeurs texte (modèle, libellés) ne sont plus lues comme des nombres : plus de fausses alertes de l'historique

### LoRa
- **Trame DATA_GENERIC** : plusieurs attributs dans une seule trame, pour les émetteurs autres que TIC (ZiPulses LoRa)
- La **version du firmware** d'un émetteur est relue après un réappairage, sans attendre le redémarrage de la box

### LiXee-Box Pro
- **Même firmware** pour la ZiWiFi32 et la LiXee-Box Pro, carte détectée au démarrage
- **Mise à jour du module Zigbee** depuis Zigbee → Config Zigbee, réseau et appareils conservés
- **LED RGB d'état** (Bluetooth en bleu, appairage LoRa en vert, réinitialisation en rouge) et pilotable par l'API `/api/led`, les règles et les groupes d'actions : allumée, clignotante ou en respiration, couleur, luminosité, durée

### Accès et LiXee-Assist
- **Connexion de LiXee-Assist** refusée (400) sur une box protégée par mot de passe : le formulaire de connexion envoyé en blocs (chunked) est maintenant lu
- **Adresse locale réécrite** dans LiXee-Assist (« https://.lixee… ») quand le tunnel n'était pas configuré
- Une page ouverte dont la session a expiré renvoie une seule fois vers la page de connexion
- **16 sessions** au lieu de 4 : les connexions de l'appli, du kiosque et du navigateur ne se chassent plus entre elles
- Journal de debug : raison de chaque accès refusé et connexions réussies, sans les erreurs de requêtes mal formées qui le remplissaient

### Réseau
- **mDNS** : le service `_http._tcp` publie le fabricant, le modèle (ziwifi32 ou pro), la version, l'adresse MAC et la version de l'API, pour la découverte automatique (Home Assistant…) même avec l'authentification active ([#66](https://github.com/fairecasoimeme/LiXee-Box/issues/66))
- ZiWiFi32 : l'absence de module Ethernet W5500 ne remplit plus le journal au démarrage

### Sauvegarde
- Les **codes infrarouges appris** (`ir/`) font partie de la sauvegarde et de la restauration ; ils étaient perdus jusqu'ici

## v3.1

### Énergie
- **Sous-compteurs repris d'une LiXee-Box 2.x** absents du graphe « Usage d'électricité » et de la répartition : la v2.x rangeait leur consommation sous l'index tarifaire en cours, que la v3 ne lisait pas. Cet historique est de nouveau compté, avec ce que la v3 enregistre depuis la migration, et retiré des index du Linky comme avant
- **Changement d'heure** : les dates du graphe sur 30 jours, la comparaison avec la veille, le contrôle du budget de la veille et la présence sur 24 h calculaient « hier » en reculant de 24 h ; le jour d'un changement d'heure (23 ou 25 h), une date apparaissait en double et une autre manquait. La veille est désormais calculée au calendrier
- Le trou du **25/10/2026** visible sur les box migrées vient de la v2.x : le jour du passage à l'heure d'hiver, sa journée a été recalculée à 0 entre 23 h et minuit (même défaut). Cette consommation n'a pas été enregistrée et ne peut pas être reconstituée

### Notifications
- **Changement de tarif** : bandeau tarif figé et notification jamais envoyée sur certaines box. Le tarif en cours est de nouveau lu uniquement dans « Tarif en cours (report) » (FF66/16), que le ZLinky envoie à chaque changement, en standard comme en historique, comme en v2.x

### Pont Matter
- **Mesure de puissance électrique (0x0090)** : `NumberOfMeasurementTypes` valait 1 alors que la box expose tension, courant, puissance active et puissance apparente ; il vaut désormais 4, et la liste `Accuracy` décrit ces quatre mesures (la puissance active y est marquée estimée tant qu'elle est déduite de la puissance apparente). Les listes de précision des clusters 0x0090 et 0x0091 contiennent maintenant la plage exigée par la spécification ([#47](https://github.com/fairecasoimeme/LiXee-Box/issues/47))

### Interface
- **Répartition énergétique** : grille à colonnes fixes (couleur, nom, énergie, coût) ; en vue jour, mois ou année, le coût ne passe plus à la ligne sous le carré de couleur

## v3.0

### Nouveau firmware ESP-IDF
- Firmware **réécrit sous ESP-IDF 5.5.2** (le framework officiel d'Espressif) à la place d'Arduino, avec les mêmes pages, la même API et les mêmes fichiers de configuration que la v2.x
- Interface web servie compressée (gzip) : pages plus rapides, place libérée sur la box
- **Table des partitions identique à la v2.x** : une box neuve en v3 et une box migrée ont la même organisation (application 4,5 Mo, LittleFS 7 Mo)
- Compatibilité conservée avec **LiXee-Assist** (appairage Bluetooth, interface, widgets, kiosque) et avec les routes de la v2.x

### Pont Matter (nouvelle fonctionnalité)
- La LiXee-Box devient un **pont Matter** : jusqu'à 32 appareils **Zigbee**, **LoRa**, **thermostats virtuels** et **groupes d'actions**, publiés dans **Home Assistant**, **Apple Maison** et les autres contrôleurs Matter, sans MQTT
- Chaque appareil Matter est construit à partir des états de son template : capteurs, prises et mesures électriques, ZLinky (Zigbee et LoRa), volets avec position, thermostats et climatiseurs, boutons (appui simple, multiple, long)
- Les commandes reçues de Matter passent par les actions du template (volet : monter, descendre, stop, position)
- **Code d'appairage propre à chaque box**, tiré au hasard et conservé
- Fenêtre d'appairage pour ajouter un deuxième contrôleur, choix des appareils publiés, Factory Reset Matter
- Activation depuis **Passerelle → Matter** (désactivé par défaut)
- ⚠️ **Certificat de développement** (pas de certification CSA) : Home Assistant (avec Test DCL), Apple Maison et Amazon Alexa l'acceptent ; Google Home n'accepte que les appareils certifiés
- **Amazon Alexa** : un volet ne peut pas être ajouté à une routine ; publiez deux groupes d'actions (ouvrir, fermer) comme interrupteurs Matter en mode impulsion

### Migration depuis la v2.x
- Une LiXee-Box en v2.x passe en v3 **par sa mise à jour habituelle** (`update.tar`, manuelle ou automatique), sans ordinateur
- Au premier démarrage, la v3 reprend le réseau, les **appareils Zigbee et LoRa** (rien à réappairer), la configuration et les **historiques** (énergie, puissance, courbe 24 h)
- **Avant de migrer** : faites une sauvegarde (**A propos → Sauvegarde**), faites la mise à jour depuis le réseau local plutôt que par le tunnel, et gardez environ **4,5 Mo libres** sur la box pendant l'installation
- **Retour en v2.x par ordinateur uniquement** (flash complet de la v2.x) : la v3 refuse une mise à jour vers un firmware Arduino

### Réseau
- **Ethernet prioritaire, WiFi en secours** : le WiFi est coupé quand l'Ethernet est connecté et relancé si le câble reste débranché 30 s
- **Provisionnement Bluetooth** (LiXee-Assist) en tâche de fond : il ne bloque plus le démarrage. La LED verte clignote pendant l'attente
- La **remise à zéro** (3 coupures) remet aussi l'Ethernet en DHCP ; la LED verte la confirme par 10 clignotements rapides

### Mises à jour
- Mise à jour **automatique** disponible sans le mode développeur ; la source (releases GitHub de la LiXee-Box) n'est plus modifiable
- Pastille de nouvelle version sur **A propos** et sur **Mise à jour** ; une version plus ancienne que celle installée n'est plus signalée comme nouvelle
- L'image est **contrôlée avant installation** (ESP32-S3, nom du projet, SHA-256) ; la restauration d'une sauvegarde s'applique au redémarrage
- Les données gardées en mémoire (courbe de puissance 24 h, statistiques de puissance) sont **enregistrées avant chaque redémarrage**
- La sauvegarde contient aussi les identifiants WiFi
- Page Firmware : version d'ESP-IDF et identifiant de build

### Zigbee
- **État radio** : mêmes icônes que la v2.x selon l'erreur, avec la date du dernier contact
- Les échecs des requêtes réseau de la ZiGate vers un **appareil sur pile** sont ignorés (alertes F0, E9, D4 sans raison) ; ils restent signalés sur secteur. Pas d'alerte pour un appareil sans nom
- La version logicielle d'un appareil sur pile n'est plus lue à chaque démarrage (il dort)
- Source d'alimentation (pile ou secteur) lue à l'appairage
- **Télécommande IR Zosung** (TS1201) : les codes appris deviennent des actions de l'appareil, utilisables dans les règles et les groupes d'actions ; icône NodOn
- Heure envoyée aux appareils Tuya qui la demandent
- Compteurs d'énergie Tuya : datapoints ramenés aux attributs standard

### LoRa 2.4 GHz
- Lectures à la demande plus fiables : sans réponse, chaque essai change l'instant d'émission et la longueur du préambule, et la lecture suivante repart du réglage qui a fonctionné
- Identification du **ZLinky LoRa en firmware 1.1.0** : la requête part 35 ms après sa trame au lieu de 20 ms

### Interface
- Box sans aucun appareil : l'accueil ouvre l'**assistant d'appairage**, LoRa si le module est présent, Zigbee sinon
- Volets : curseur de position visible sur les pages Appareils et Tableau de bord
- Répartition énergétique : légende alignée (couleur, nom, énergie, coût)
- Infos système : occupation de la NVS
- Outil Historique : seuls les fichiers `.json` sont listés

### API
- Routes **Matter** : `/api/matter/status`, `/api/matter/config`, `/api/matter/excluded`, `/api/matter/expose`, `/api/matter/open-window`, `/api/matter/factory_reset` (voir le README)

### Retiré
- Notifications par e-mail, client UDP, émulation Shelly
- Console ZiGate : boutons Mode brut / Mode normal

### Installation par ordinateur
Fichiers à flasher (box neuve ou retour à zéro, ⚠️ efface la configuration) : `bootloader.bin` @ 0x0, `partitions.bin` @ 0x8000, `ota_data_initial.bin` @ 0xe000, `firmware.bin` @ 0x10000, `littlefs.bin` @ 0x910000. Voir le README.

## v2.27a

### Tableau de bord Énergie : sous-compteurs
- **Sous-compteurs comptés deux fois** dans « Usage d'électricité » et « Répartition » : un sous-compteur (radiateur, prise…) est en aval du Linky, sa consommation est donc déjà dans les index du Linky et doit en être retirée. Elle n'était retirée que de l'index tarifaire sous lequel le sous-compteur l'avait rangée ; or en mode Standard, l'index en cours était lu dans le libellé du tarif, propre à chaque fournisseur, et retombait souvent sur l'index 1 (HC). Pendant les heures pleines, rien n'était retiré : l'heure affichait Linky + radiateurs. L'index en cours vient désormais de NTARF (FF66/513), et la soustraction se fait au prorata des index de chaque tranche, ce qui corrige aussi l'affichage de l'historique déjà enregistré
- **Coût des sous-compteurs** (infobulle d'« Usage d'électricité », « Répartition », export CSV) : il était toujours calculé au prix HC, et, dans l'infobulle et l'export CSV, sans la taxe par kWh appliquée aux index. Il suit désormais le tarif réellement en cours à chaque tranche (prix moyen des index du Linky sur la tranche), avec la même taxe que les index
- **Prix arrondis à 2 décimales** dans les graphes : un prix de 0,2068 €/kWh était compté 0,21, et un prix d'eau de 0,004 €/L tombait à 0. Les prix sont transmis avec 6 décimales

### Réseau (Config LAN)
- **W5500 détecté à tort sur une carte qui n'en a pas** : le pilote d'ESP-IDF 4.4 ne vérifie pas la puce (il lit son registre de version sans le contrôler), son installation réussissait donc même sans W5500. La box vérifie désormais la puce elle-même (registre VERSIONR = 0x04 après une impulsion de reset) ; sans W5500, la broche de reset est relâchée et la box fonctionne en WiFi comme avant
- Journal de connexion WiFi : il affichait l'IP fixe de la configuration même en DHCP, ce qui laissait croire qu'elle était utilisée. Il indique maintenant `mode : DHCP` ou `mode : IP fixe ...`
- **Configuration WiFi vide quand la box démarre en Ethernet** : elle n'était lue qu'au démarrage du WiFi, qui n'a pas lieu quand l'Ethernet suffit. La page Config LAN affichait alors le WiFi en IP fixe au lieu de DHCP, et l'enregistrer basculait le WiFi en IP fixe avec un mot de passe vide. La configuration WiFi est désormais lue au démarrage dans tous les cas
- `/api/system` : `network.wifi.ip`, `netmask` et `gateway` donnent les adresses réellement utilisées quand le WiFi est connecté (en DHCP, c'était l'IP fixe saisie dans la configuration) ; nouveau champ `network.wifi.dhcp` (le champ `mode` existant valait toujours 0)

### API : noms uniformisés
- Les routes publiques suivent désormais **`/api/<groupe>/<ressource>`**, en minuscules ; un appareil se désigne par le paramètre **`ieee`** (`IEEE` et `id` restent acceptés) ; les graphes d'énergie lisent `ieee` et `time` par leur nom (et toujours par position pour les anciens appels)
- **Les anciens noms restent servis** par réécriture d'URL, avec la même réponse : aucun client existant (application, widgets, Home Assistant, scripts) n'est à modifier
- Correspondances : `/getSystem` → `/api/system`, `/api/wifiSignal` → `/api/network/wifi-signal`, `/getDevices` → `/api/devices`, `/getDevice` → `/api/device`, `/getEnergyDevice` → `/api/device/energy`, `/getPowerDevice` → `/api/device/power`, `/getTemplates` → `/api/templates`, `/getLinky` → `/api/energy/linky`, `/api/tariff` → `/api/energy/tariff`, `/getSubMeters` → `/api/energy/submeters`, `/loadEnergyChart` → `/api/energy/chart`, `/exportEnergyChart` → `/api/energy/chart/export`, `/api/stats` → `/api/notifications/stats`, `/api/debug` → `/api/notifications/debug`, `/api/tunnelStatus` → `/api/tunnel/status`, `/api/tunnelActivate` → `/api/tunnel/activate`, `/api/tunnelActivateStatus` → `/api/tunnel/activate/status`
- Les routes de l'API répondent à leur **nom exact** : une route ne capture plus celles qui la prolongent (`/api/notifications` captait `/api/notifications/stats`)
- `/api/system` donne aussi l'état de l'**Ethernet** (`network.ethernet`) et l'interface utilisée (`network.active`) ; les champs existants ne changent pas
- Section API du README réécrite : conventions, table de toutes les routes avec leur ancien nom, exemples

### Mise à jour
- Flasher le firmware **et** mettre à jour le système de fichiers (`data/web/js/functions.min.js.gz`), puis redémarrer (le script est versionné : pas besoin de vider le cache du navigateur)

## v2.26

### Appareils à plusieurs canaux (issue #44)
- **Champ `endpoint` dans les templates** : une ligne d'état peut désigner le canal (endpoint Zigbee) qu'elle lit. Sans ce champ, rien ne change (n'importe quel canal, comme avant). Les modules à plusieurs sorties exposent ainsi un état par canal
- **Aqara T2 double relais `lumi.switch.acn047`** : L1 et L2 (marche / arrêt et état de chaque canal), puissance, consommation, tension
- Attributs **flottants** (type ZCL 0x39) décodés, par exemple la puissance des modules Aqara
- **MQTT et WebPush** : l'attribut d'un canal porte un nom lisible (`0_ep2`) au lieu d'un nombre calculé
- **Home Assistant** : un interrupteur par canal (L1, L2), relié à l'état de ce canal
- **Règles** : les conditions sur un canal précis sont proposées et évaluées correctement

### LoRa 2.4 GHz
- **Mise à jour du firmware du ZLinky LoRa (OTA)** depuis Config → LoRa, comme en Zigbee : bouton de mise à jour sur la fiche de l'appareil, envoi du fichier, puis **barre de progression sur la fiche** (inutile de rester sur la page)
- **OTA par fenêtre** : les blocs partent par fenêtres de 16, un seul accusé de réception par fenêtre (au lieu d'un par bloc), avec reprise au premier bloc manquant : environ 35 min au lieu de 50 pour un firmware complet (estimation, à confirmer sur le terrain). ⚠️ Nécessite un firmware ZLinky LoRa qui gère les fenêtres (voir `doc/LORA_PROTOCOL.md`)
- **Version du firmware** du ZLinky LoRa lue à l'appairage (cluster Basic, attribut `0xFF01`) et affichée sur la fiche LoRa et la fiche produit
- Un **ZLinky appairé en LoRa devient automatiquement le Linky** de la configuration Énergie, comme en Zigbee
- Aux SF plus rapides que SF11 (réglage par défaut), le préambule des requêtes POLL est allongé pour garder la même durée qu'en SF11 et laisser au ZLinky le temps de les entendre
- Alertes TIC du mode Historique (trame EXTENDED `0x0B`) prises en compte
- Protocole radio documenté dans `doc/LORA_PROTOCOL.md`

### Ethernet (W5500)
- **Port Ethernet filaire** sur les cartes équipées d'un W5500 (SPI : CS GPIO10, SCLK GPIO12, MOSI GPIO11, MISO GPIO13, INT GPIO14, RST GPIO9, 20 MHz, bus SPI3 ; le bus SPI2 reste au module LoRa). Pilote W5500 d'ESP-IDF, déjà présent dans le core : aucune bibliothèque ajoutée
- **Ethernet prioritaire** : câble branché et adresse obtenue au démarrage, le WiFi n'est pas démarré (environ 40 Ko de mémoire interne économisés). Sans câble au démarrage, la box démarre en WiFi comme avant
- **Relais WiFi** : si l'Ethernet perd son adresse plus de 30 s (câble débranché, DHCP…), le WiFi est démarré s'il est configuré. L'Ethernet redevient la route par défaut dès son retour. Sans WiFi configuré, la box attend le câble
- Tant que l'Ethernet a une adresse, le **provisioning BLE** n'est jamais lancé et le WiFi ne fait pas de tentatives de reconnexion (elles bloquaient la boucle jusqu'à 30 s)
- **Page Config → LAN** (anciennement « WiFi ») : sur une carte avec W5500, choix du **mode de connexion** — *Automatique* (Ethernet prioritaire, WiFi en secours), *Ethernet seul* (le WiFi n'est jamais démarré) ou *WiFi seul* (l'Ethernet n'est pas utilisé). La section que le mode n'utilise pas est grisée, et chaque section indique si elle est active, prioritaire ou de secours. Réglages Ethernet : **DHCP ou IP fixe** (adresse, masque, passerelle, DNS), enregistrés dans `/config/configEthernet.json` puis redémarrage. Sans W5500, la page reste celle du WiFi
- Le **RAZ par 3 redémarrages rapides** remet aussi le mode Automatique et le DHCP (une IP fixe erronée ou le mode Ethernet seul sans câble rendraient la box injoignable)
- Page **État réseau** : carte Ethernet (câble, adresse, masque, passerelle, DNS, MAC, débit et duplex du lien, interface active)
- MQTT, tunnel, NTP, mDNS (`LIXEEBOX-xxxx.local`) et serveur web fonctionnent sur l'une ou l'autre interface
- Une carte **sans W5500** n'est pas affectée : la puce n'est pas détectée et le firmware fonctionne en WiFi comme avant

### API pour le kiosque LiXee-Assist
Nouvelles routes en lecture (sauf `/api/delestage/restore`), protégées comme les autres (session ou Basic Auth en accès direct, session seule par le tunnel). Les paramètres se lisent **par nom**, les réponses font quelques Ko et ne contiennent **aucun secret**. Une box plus ancienne répond 404 sur ces routes : l'application peut s'en servir pour garder ses contournements.

- **`GET /api/energy/config`** : la configuration Énergie **sans les mots de passe** (l'application n'a plus besoin de lire `configGeneral.json` en entier par `/readFile`). Prix : `tarifIdx2`…`tarifIdx10` → attributs d'index 256…272, prix nuls ou absents omis. `delestage` : prises délestées
  ```json
  {"zlinky":"00158d0001a2b3c4","production":"","gaz":"","water":"00158d0009f8e7d6",
   "linkyMode":1,
   "prices":{"256":0.1612,"258":0.2068},
   "subscription":{"abo":15.65,"cspe":0.0225,"cta":1.2},
   "gas":{"price":0.12,"coeff":10,"unit":"m3"},
   "water":{"price":0.004,"coeff":1,"unit":"L"},
   "subMeters":[{"index":0,"ieee":"a4c138...","alias":"Véhicule","color":"#e74c3c","enabled":true}],
   "thresholds":{"budget":{"enabled":true,"monthEur":80},
                 "overPower":{"enabled":false,"w":6000},
                 "dailyAnomaly":{"enabled":true,"percent":30},
                 "nightWaterLeak":{"enabled":true,"litres":1},
                 "waterLeak":{"enabled":false,"litres":5},
                 "freeze":{"enabled":false,"centiDeg":300,"sensor":""}},
   "delestage":["a4c1380000000001"]}
  ```
- **`GET /api/power/peaks?days=90`** (1 à 90, défaut 90) : **puissance par jour**, conservée 90 jours dans `/hst/powerStats.json` (écrit au plus une fois par heure). Le Linky coupe sur un dépassement qui dure de l'ordre d'**une minute** : un pic isolé ne dit rien du risque de coupure. Chaque jour porte donc trois niveaux, calculés sur la puissance apparente (injection exclue, mesures supérieures à 1,5 × la puissance souscrite écartées) :
  - `instVA` : pic **instantané** (la plus forte mesure) ;
  - `va1m` : pic de la **moyenne sur 1 minute** glissante, celle qui fait couper le Linky ;
  - `va10m` : pic du **plateau sur 10 minutes**, la charge durable qui sert à juger l'abonnement.

  `va` est la valeur de référence du jour : en mode **Standard**, la valeur officielle du compteur, SMAXSN du jour (0B04/1293), la veille étant clôturée par SMAXSN-1 (FF66/530) → `"source":"meter"` ; en mode **Historique** (pas de SMAXSN), `va1m` → `"source":"sampled"`. Un jour Standard sans SMAXSN reçu retombe sur `va1m` et le signale par `"source":"sampled"` dans son entrée.
  `minutes` : nombre de minutes du jour dont la moyenne a atteint 50, 60, 70, 80, 90 ou 100 % de la puissance souscrite (cumulé : une minute à 92 % compte dans 50…90 ; tranches à 0 omises). `measuredMin` : minutes effectivement mesurées. `subscribedVA` n'apparaît dans un jour que si l'abonnement était différent. Valeurs inconnues : `null`
  ```json
  {"subscribedVA":9000,"source":"meter",
   "peaks":[{"date":"2026-10-12","va":7900,"instVA":8350,"va1m":7710,"va10m":5480,"floorW":310,
             "measuredMin":1438,"minutes":{"50":95,"60":41,"70":12,"80":4}},
            {"date":"2026-10-13","va":4200,"instVA":4410,"va1m":4120,"va10m":3050,"floorW":null,
             "measuredMin":1012,"minutes":{}}]}
  ```
- **Triphasé : par phase**. Le Linky coupe sur **chaque** phase : `instVA`, `va1m`, `va10m` et `minutes` sont aussi donnés dans `phases` (une entrée par phase), rapportés à `phaseSubscribedVA` (un tiers de la puissance souscrite). Le niveau du jour (`va`, `instVA`…) porte alors sur le total. Standard : puissance de chaque phase (SINSTS1 à 3 : 0B04/1295, 2319, 2575), total = leur somme, et `meterVA` officiel par phase quand il est connu (SMAXSN-1 : FF66/530 à 532 ; pour le jour en cours, seule la phase 1 est publiée). Historique : puissance totale (PAPP), phases calculées d'après les intensités IINST1 à 3 (200 VA/A, comme le reste du firmware) ; la puissance souscrite d'un compteur historique triphasé vaut 3 × ISOUSC × 200 VA (ISOUSC est l'intensité d'une phase)
  ```json
  {"subscribedVA":12000,"triphase":true,"phaseSubscribedVA":4000,"source":"sampled",
   "peaks":[{"date":"2026-10-12","va":7100,"instVA":7600,"va1m":7020,"va10m":5200,"floorW":420,
             "measuredMin":1440,"minutes":{"50":30},
             "phases":[{"phase":1,"meterVA":3650,"instVA":3900,"va1m":3610,"va10m":2900,"minutes":{"50":210,"60":95,"70":40,"80":12,"90":2}},
                       {"phase":2,"instVA":2100,"va1m":1980,"va10m":1500,"minutes":{"50":3}},
                       {"phase":3,"instVA":1700,"va1m":1650,"va10m":1200,"minutes":{}}]}]}
  ```
- **`GET /api/power/summary`** : de quoi juger l'**abonnement** et le risque de coupure
  - `worst` : pires `instVA`, `va1m` et `va10m` des 90 derniers jours, avec leur date ;
  - en triphasé, `worst.phases` donne les pires valeurs de chaque phase, et `months[].phases` le détail mensuel par phase ;
  - `frequency` (`frequencyBasis` : `total` en monophasé, `phases` en triphasé, où un jour compte dès qu'**une** phase a atteint la tranche de sa propre limite) : pour chaque tranche, jours où la moyenne sur 1 min l'a atteinte sur les 7, 30 et 90 derniers jours mesurés, date du dernier, et `rate` : `daily` (au moins 70 % des jours), `weekly` (au moins 1 jour sur 10), `monthly` (au moins 1 jour sur 40), `rare`, `never`, ou `unknown` (moins de 7 jours observés ; un jour compte comme observé à partir d'1 h de mesures) ;
  - `months` : vue mois par mois sur **24 mois**, pour voir les périodes de l'année (hiver…) : pics, minutes et jours par tranche
  ```json
  {"subscribedVA":9000,"bands":[50,60,70,80,90,100],
   "worst":{"instVA":{"va":8350,"date":"2026-10-12"},"va1m":{"va":7710,"date":"2026-10-12"},
            "va10m":{"va":5480,"date":"2026-10-12"}},
   "frequency":{"50":{"days7":5,"days30":19,"days90":52,"observedDays":88,"last":"2026-10-13","rate":"weekly"},
                "80":{"days7":1,"days30":2,"days90":3,"observedDays":88,"last":"2026-10-12","rate":"monthly"},
                "90":{"days7":0,"days30":0,"days90":0,"observedDays":88,"last":null,"rate":"never"}, "...":{}},
   "months":[{"month":"2026-10","observedDays":13,"subscribedVA":9000,"instVA":8350,"va1m":7710,"va10m":5480,
              "minutes":{"50":410,"60":150,"70":38,"80":4},"days":{"50":11,"60":6,"70":3,"80":1}}]}
  ```
- **`GET /api/power/floor?days=30`** (1 à 90, défaut 30) : **consommation plancher par jour**, c'est-à-dire la plus petite consommation horaire entre 1 h et 5 h, en W, calculée sur les index du compteur. Une heure avec production est ignorée. Calculée à 5 h ; `null` si les index n'ont pas pu être relevés (box redémarrée pendant la nuit…). Également présente dans `/api/power/peaks` (`floorW`)
  ```json
  {"floor":[{"date":"2026-10-12","w":310},{"date":"2026-10-13","w":null}]}
  ```
- **`GET /api/alerts?since=<id>`** : les **20 dernières alertes**, lisibles **sans être consommées** (la file lue par `/getAlert` se vide à la lecture et prive le téléphone de ses notifications). Chaque alerte a un `id` croissant, conservé au redémarrage (`/hst/alerts.json`) ; `since` ne renvoie que les plus récentes. `level` va de 0 à 3. Une même alerte répétée dans les 10 minutes (dépassement signalé à chaque trame…) n'occupe qu'une place. Le flux existant (file, notifications, push) ne change pas
  ```json
  {"alerts":[{"id":42,"ts":"14/10/2026 18:42","type":"over_budget","level":0,
              "title":"💸🚨Dépassement de budget","message":"...","value":4200,"threshold":4000}],
   "lastId":42}
  ```
- **`GET /api/delestage`** : état du délestage. `devices` liste les prises délestées ; `cut` vaut `true` pour celles coupées par le délestage en cours. `since` / `lastEnd` : début du délestage en cours ou du dernier, fin du dernier (`null` si inconnus). `reason` : `meter` (dépassement signalé par le compteur) ou `anticipation`. `minuteVA` : moyenne de la dernière minute (-1 si inconnue). `minuteLoadPercent` : charge de la dernière minute en % de la limite — total en monophasé, **phase la plus chargée** en triphasé ; c'est sur elle que se décident le délestage anticipé et le rallumage
  ```json
  {"active":true,"since":"14/10/2026 18:42","lastEnd":"13/10/2026 07:15","reason":"meter",
   "restoreMinutes":5,"restorePercent":80,"anticipationPercent":0,
   "minuteVA":5230,"subscribedVA":9000,
   "devices":[{"ieee":"a4c1380000000001","name":"Radiateur salon","cut":true}]}
  ```
- **`POST /api/delestage/restore`** : rallume les prises coupées (bouton « Rallumer »). La commande part au tour de boucle suivant → `202 {"status":"pending"}` ; relire `/api/delestage` pour l'état
- **`GET /api/tariff`** : trois champs ajoutés **après** les champs existants, qui ne changent pas
  - `index` : attribut de l'index en cours (256…272), d'après NTARF en Standard et la période tarifaire en Historique ; `null` si inconnu
  - `price` : prix du kWh en cours, `null` s'il n'est pas saisi
  - `nextChange` : prochain changement de tarif `"HH:MM"`, `null` si inconnu. Tempo : 06:00 et 22:00. HC/HP et EJP : d'après les heures de bascule **observées** (la configuration ne contient pas de plages d'heures creuses) — connu après la première journée complète. Base : toujours `null`
  ```json
  {"show":true,"tariff":"Heures Pleines","bgColor":"#154360","isTempo":false,
   "today":{...},"tomorrow":{...},
   "index":258,"price":0.2068,"nextChange":"22:00"}
  ```

### Délestage
- **Rallumage automatique** : les prises coupées sont rallumées quand la puissance (moyenne sur 1 minute, la durée sur laquelle le Linky coupe) est restée **5 minutes sous 80 %** de la puissance souscrite (réglable dans Config → Énergie → Délestage automatique ; 0 minute = jamais). Seules les prises **allumées avant la coupure** sont rallumées, et le fichier `/config/delestage.json` note la fin (`state` à `"0"`, `dateOff`). Avant, rien ne rallumait jamais les prises
- L'état des prises avant coupure n'est plus écrasé : le compteur signale le dépassement à chaque trame, et chaque trame ré-enregistrait l'état… alors déjà « éteint ». Le fichier n'est plus réécrit qu'au début et à la fin du délestage ; une prise rallumée à la main pendant le délestage est recoupée (au plus une fois par minute)
- **Délestage anticipé** (option, désactivé par défaut) : couper les prises dès que la moyenne sur 1 minute atteint un pourcentage de la puissance souscrite, avant que le compteur ne coupe. Le seuil est forcé au-dessus du seuil de rallumage, pour éviter de couper et rallumer en boucle
- Décocher **toutes** les prises du délestage les retire bien de la configuration (la liste n'était jamais vidée)

### Corrections
- **Serveur web figé** (issue #46 : connexion acceptée, aucune réponse) : les files partagées entre la boucle principale et le serveur web (mises à jour des appareils, notifications, alertes) sont protégées ; deux tâches pouvaient les corrompre en même temps. `/getLinky` et `/readFile` répondent toujours (une erreur au lieu de laisser la requête sans réponse) ; `/getDevices` ne libère plus un verrou qu'il ne détient pas
- **ZiPulses en compteur d'eau ou de gaz** : les impulsions étaient bien reçues mais rien ne s'affichait sur le tableau de bord ; l'historique est de nouveau alimenté (sans lissage sur le temps : un compteur à impulsions se tait légitimement tant que rien n'est consommé)
- **Scan des réseaux WiFi** quand la box fonctionne en Ethernet (WiFi éteint) : la liste restait vide ou la page attendait indéfiniment. La radio est allumée le temps du scan puis éteinte
- **Coefficients gaz et eau décimaux** : relus en entier au démarrage, ils étaient tronqués (0,01 m³/impulsion devenait 0). Ils sont aussi affichés avec toutes leurs décimales (au lieu de 2) dans la page de configuration et les graphes
- **Unités gaz et eau** : « kWh » était tronqué en « kW » (2 caractères au plus) ; 7 caractères désormais
- **Seuils des alertes avancées perdus au redémarrage** (puissance, gel, anomalie journalière, fuite d'eau, durées et délais entre alertes) : enregistrés en texte, ils étaient relus comme absents et revenaient à leur valeur par défaut
- **Alertes de fuite d'eau et bilan quotidien** : la consommation d'eau était lue sur un attribut que rien n'alimente (toujours 0) ; elle est lue sur l'index (0702/0) comme le graphe, coefficient appliqué

### Mise à jour
- Flasher le firmware **et** mettre à jour le système de fichiers (`data/tp/0.json`, `data/web/js/rules.js.gz`), puis redémarrer

## v2.25

### Corrections
- **Règles Timer avec « Maintien »** (issue #45) : une règle avec un maintien supérieur à 0 ne se déclenchait **jamais**. Les règles étaient rechargées chaque minute juste avant leur évaluation, ce qui remettait le décompte à zéro. Le même défaut rendait inopérants l'**intervalle minimum** et le **max par jour**. L'état des règles est désormais conservé ; une tolérance de 2 s évite qu'un maintien de 60 s n'attende une évaluation de plus
- **« Pas vu depuis plus de 1 heure » et puissance à 0 dans l'API** (suite de l'issue #42) : l'âge du dernier contact était calculé en comparant deux horloges différentes (heure NTP de la box et horloge système). Un ZLinky qui venait d'émettre pouvait être déclaré muet : ses puissances étaient remises à 0 chaque minute. Les deux dates viennent maintenant de la même horloge
- Le journal de debug ne signale plus un appareil muet **qu'une fois**, puis « de nouveau vu » à son retour (au lieu d'une ligne par minute)
- **Graphe « Usage d'électricité » après une coupure** : toute l'énergie consommée pendant la coupure était comptée sur l'heure du retour, d'où un pic énorme. Le lissage se déclenche désormais dès 45 min sans mesure (et plus seulement au-delà de 100 kWh), et répartit l'énergie sur les heures **réellement** concernées, y compris celles de la veille pour une coupure de nuit, sans toucher aux heures déjà enregistrées

### Thermostats
- Capteur de température jugé « HS » à tort : le délai par défaut passe de **60 min à 3 h** (un capteur sur pile n'émet souvent que lorsque la température varie). Les zones réglées sur l'ancien défaut sont mises à jour automatiquement
- Un échec d'envoi **vers** le capteur (erreur D4, fréquente sur un capteur qui dort) ne suffit plus à le déclarer HS : seule compte l'absence de trame
- La **marche forcée** fonctionne même capteur HS (elle était recoupée aussitôt)
- Une **zone désactivée** affiche « Zone désactivée » (et non « Capteur HS »), et les boutons Marche / Arrêt l'expliquent au lieu de ne rien faire
- Un capteur HS affiche la raison : capteur introuvable, aucune température lue, ou aucune trame depuis X min

### LoRa 2.4 GHz
- **Rendez-vous d'appairage de retour en SF11** : le SF10 de la v2.24 empêchait d'appairer les ZLinky LoRa actuels
- **Préambule de 8 symboles** (au lieu de 16), comme le firmware ZLinky LoRa à jour : une émission de 8 symboles coûte moins d'énergie au ZLinky, ce qui fiabilise l'émission sur les compteurs à faible budget d'alimentation
- **Identification de l'objet par lecture d'attribut** : après l'appairage, la box lit le `device_id` (cluster Basic `0x0000`, attribut `0xFF00`) puis le `model` (`0x0005`) pour appliquer le bon template, au lieu de supposer un ZLinky. Un ZLinky dont le firmware ne connaît pas encore ces attributs est reconnu comme tel ; les ZLinky déjà appairés ne changent pas
- À la première ouverture d'une box sans appareil, l'**assistant d'appairage LoRa** est proposé en priorité dès qu'un module LoRa est présent (avec ou sans Zigbee)
- Outil de test `recepteur/lora_rx_quality` aligné sur le préambule de 8 symboles

### Diagnostic
- La réponse d'un appareil à une écriture d'attribut (acceptée ou refusée) apparaît dans le log série (`[WriteAttr]`)

### Divers
- Icônes `icon_1` et `icon_SNZB-01P` ramenées en 128 × 128 (447 Ko → 35 Ko chacune) : le paquet de mise à jour passe de 4,7 à 3,9 Mo et tient sur les box dont l'espace disque est plus chargé

### Mise à jour
- Flasher le firmware **et** mettre à jour le système de fichiers (icônes `data/web/img/icon_1.png` et `icon_SNZB-01P.png`), puis redémarrer

## v2.24

### Corrections
- **Puissance instantanée à 0 dans l'API** (`/getLinky`, `/getDevice`) et journal de debug rempli de « Pas vu depuis plus de 1 heure » (issue #42) : la date de dernier contact du ZLinky n'était pas mise à jour pour les trames reçues par la ZiGate en trame brute (clusters propriétaires, dont le FF66). La box le croyait muet depuis plus d'une heure et remettait ses puissances à zéro chaque minute, alors que ses données arrivaient normalement. La date est désormais mise à jour à chaque trame reçue, en Zigbee comme en LoRa (même défaut sur le ZLinky LoRa, dont la date restait celle de l'appairage)
- **Pages en erreur ou blanches** (régression v2.23) : l'encodage de la page était déclaré trop loin dans l'en-tête ; le navigateur décodait mal les scripts, qui ne se chargeaient plus (`getFormattedDate` introuvable…). Même après un CTRL + F5
- **Page Config → Règles blanche** sur une box à la mémoire chargée : la page est désormais construite en PSRAM, au lieu d'être tronquée sans aucun message
- **Règles sur un texte** (ex. tarif en cours FF66/16 avec `!=`) : la condition était toujours vraie. Les espaces de remplissage des libellés TIC (« HC ROUGE        ») et les espaces doubles sont maintenant ignorés dans la comparaison, et un attribut déclaré texte par le template est toujours comparé comme un texte (un libellé fait uniquement de lettres A à F était pris pour un nombre hexadécimal)
- Appareils de **device_id 0** (boutons On/Off) : leur template n'était jamais appliqué (ni affichage, ni bind, ni rapports)
- Une commande On/Off reçue d'un bouton n'est plus interprétée à tort comme une réponse de lecture d'attribut

### Nouveaux appareils / templates
- **SONOFF SNZB-01P** (bouton) : action `single` / `double` / `long`, utilisable dans les règles et en MQTT, niveau de batterie et tension

### LoRa 2.4 GHz
- Le **rendez-vous d'appairage** passe en **SF10** (SF11 auparavant) : temps d'émission divisé par deux, donc plus de tentatives dans la fenêtre de 30 s et une confirmation plus rapide. ⚠️ Le ZLinky LoRa doit utiliser le même SF de rendez-vous pour être appairé ; un ZLinky déjà appairé n'est pas concerné
- Nouvel outil **`recepteur/lora_rx_quality`** : firmware de test à flasher temporairement pour mesurer la qualité de réception (taux de réception, RSSI, SNR, trames perdues, bilan toutes les 30 s sur la liaison série). Écoute passive, configuration d'appairage relue sans être modifiée. La LED reste allumée tant que la réception est bonne, s'éteint après deux intervalles sans trame et clignote sur une trame en erreur CRC

### Mise à jour
- Flasher le firmware **et** mettre à jour le système de fichiers (`data/web/js/rules.js.gz`, `data/tp/0.json`, `data/web/img/icon_SNZB-01P.png`), puis redémarrer

## v2.23

### Groupes d'actions (nouvelle fonctionnalité)
- Un **groupe d'actions** est un bouton qui déclenche **plusieurs actions sur des appareils différents** (ex. « Fermeture des volets », « Absence »). Les groupes s'affichent en **tête de la page Appareils**
- Nouvelle page **Config → Groupes d'actions** : création, modification, test et suppression
- **Icônes monochromes bleu LiXee** adaptées à la domotique (volets, température, éclairage, sécurité…) : 56 icônes en 9 thèmes, choisies dans une fenêtre ouverte depuis le bouton placé à côté du nom
- Un groupe peut être déclenché **par une règle**, en action « alors » comme « sinon ». Il est désigné par son nom : supprimer un autre groupe ne décale rien. Le **résumé de la règle** décrit l'action
- Les actions d'un groupe restent liées à l'adresse IEEE des appareils : un changement d'adresse courte ne casse pas le groupe

### Envoi cadencé des commandes (groupes et règles)
- Les commandes d'un groupe ou d'une règle à plusieurs actions partaient **toutes en même temps**, ce qui saturait la ZiGate : commandes perdues sans aucun message, volets qui ne bougeaient pas
- Elles partent désormais **une par une** : chaque commande attend l'accusé de réception (ou l'échec) de la précédente, **1 s au plus**
- Appareil momentanément sans route (erreur D4) : la box attend la fin de la recherche de route avant d'envoyer la commande suivante, au lieu de lancer toutes les recherches à la fois
- ZiGate saturée : la commande est **remise en file et renvoyée** dès qu'une place se libère, au lieu d'être perdue
- Un groupe déclenché deux fois de suite n'envoie pas deux fois les mêmes commandes

### Volets roulants
- Nouvelle action **Position 0–100 %** : curseur sur les pages Appareils, fiche appareil et tableau de bord, qui suit la position réelle en direct
- La position courante s'affiche en **pourcentage** (elle apparaissait en hexadécimal au chargement de la page : « 32 » pour 50 %)
- Une règle ou un groupe sans position renseignée n'envoie rien (la valeur par défaut aurait fermé le volet)

### État radio des appareils
- **Icône discrète** lorsque le dernier envoi vers un appareil a échoué (D4 : appareil injoignable, souvent une route cassée ; E9 : pas d'accusé…), dans **Réseau → Zigbee** et sur la page **Appareils**, mise à jour en direct
- L'icône disparaît dès que l'appareil accuse réception d'une commande

### Sécurité et accès distant
- Le **tunnel** ne peut être activé que si l'**accès sécurisé HTTP** est activé **avec un identifiant et un mot de passe**. Sinon il reste suspendu (badge « Suspendu » sur la page Tunnel)
- Une box dont l'accès sécurisé était activé **sans identifiant ni mot de passe** le voit désactivé automatiquement au démarrage, le tunnel aussi, avec une alerte expliquant pourquoi
- Page **Sécurité HTTP** : une saisie invalide ne modifie plus rien (la sécurité pouvait rester activée avec des identifiants vides, rendant la box inaccessible) ; désactiver la sécurité coupe le tunnel
- **Session expirée** : une page restée ouverte revient à la page de connexion au lieu d'interroger la box en boucle (en accès distant, chaque interrogation faisait transiter la page de connexion, ~6 Ko toutes les 5 s)
- Après connexion, retour **sur la page d'origine** plutôt que sur l'accueil
- Les **widgets LiXee-Assist** continuent de se reconnecter automatiquement

### Stabilité
- **WiFi** : une absence passagère du point d'accès au démarrage ne lance plus le provisioning BLE, qui immobilisait ~64 Ko de mémoire. Le BLE n'est proposé qu'après 10 échecs de reconnexion
- Si le BLE a tout de même été chargé, la box redémarre **une seule fois**, une fois le WiFi stable, pour récupérer cette mémoire
- **Redémarrages propres** : les redémarrages logiciels (mise à jour, surveillance mémoire, récupération BLE) se terminaient par un plantage, potentiellement en pleine écriture en flash
- **Surveillance mémoire** : le redémarrage de sécurité ne se déclenche plus sur un simple pic lors de l'envoi d'une page (le seuil bas doit durer 3 s ; seul un effondrement sous 25 Ko reste immédiat)
- **Graphes des pages Énergie** : les données sont préparées en PSRAM, ce qui supprime une chute brutale de la mémoire et le redémarrage qui suivait
- **MQTT** : la vérification du serveur ne bloque plus la box (délai 1,5 s, nouvelle tentative au plus une fois par minute)
- Suppression d'un ancien circuit de réception inutilisé (~85 Ko de PSRAM libérés)

### ZLinky LoRa — option Base (mode Historique)
- L'**historique d'énergie** est alimenté (le fichier restait à zéro), avec le libellé **BASE** à l'affichage et dans l'export CSV
- Plus d'index dupliqué dans les compteurs Heures Creuses / Heures Pleines
- La bannière **tarif en cours** de la page Énergie est renseignée

### Interface
- Éditeur de règles : une mise à jour de l'interface est prise en compte **immédiatement** (l'ancien script restait en cache jusqu'à une semaine)

### Nouveaux appareils / templates
- **SONOFF SNZB-01M** (bouton Orb 4-in-1) : une action par bouton et par type d'appui (`single_button_2`, `double_button_1`, `long_button_3`, `triple_button_4`…), utilisable dans les règles et en MQTT, et niveau de batterie

### Diagnostic
- Traces `[Action]` indiquant l'origine de chaque commande (interface, tunnel, règle, groupe, thermostat) et `[Cadence]` pour l'envoi cadencé
- Au redémarrage de sécurité, la liste des requêtes du tunnel en cours est journalisée
- Thermostat : un appareil déclaré deux fois dans une zone ne reçoit la commande qu'une fois

### Documentation
- Nouveau guide **CLIM.md** : pilotage des climatiseurs par le thermostat virtuel

### Mise à jour
- Flasher le firmware **et** mettre à jour le système de fichiers (`data/web/js/rules.js.gz`, `data/tp/514.json`, `data/tp/1.json`), puis redémarrer

## v2.22

### LoRa 2.4 GHz (nouvelle fonctionnalité majeure)
- La box reçoit désormais des objets **LoRa 2.4 GHz** en plus du Zigbee — le premier étant le **ZLinky LoRa**, qui émet ses trames TIC chiffrées (AES-128)
- Un objet LoRa est un **appareil normal** : ses données passent par le même traitement que le Zigbee, sur les mêmes clusters. Pages Énergie, historiques, export CSV, MQTT et tarif du thermostat fonctionnent **sans code dédié**
- Un nouvel objet LoRa ne demande **aucun développement** : seulement son template dans `data/tp/` (son type est annoncé à l'appairage)
- **Détection automatique** des modules présents (Zigbee et/ou LoRa) et **menu adaptatif**
- Appairage AES-128, déchiffrement AES-128-CTR + contrôle d'intégrité, **multi-émetteur** (jusqu'à 4)
- Page **Réseau → LoRa** calquée sur la page Zigbee : fiches d'appareils avec **RSSI / SNR / PDR**, assistant d'appairage dédié, distinction visuelle LoRa / Zigbee dans la liste des appareils
- **Protocole v1** : le spreading factor et le canal sont négociés à l'appairage (paramètres réseau communs), réglables depuis **Config → LoRa**
- **Lecture d'attribut à la demande** : interroger un attribut précis sans attendre le cycle périodique (~3 min 40), depuis la page de configuration ou par le bouton ⟳ de chaque ligne sur la fiche de l'appareil
- Nouvelles données TIC remontées : tarif en cours (`LTARF`/`PTEC`), numéro de série (`ADSC`/`ADCO`), horodate du compteur (`DATE`), option tarifaire (`OPTARIF`/`DEMAIN`) et courbe de charge soutirée
- Fiabilisation de l'appairage : purge des interruptions radio à chaque changement de canal et ré-armement périodique de l'écoute (une fenêtre d'appairage pouvait rester « ouverte » sans jamais rien recevoir)

### Stabilité — fin des reboots par saturation mémoire
- Les pages HTML étaient **intégralement assemblées en RAM interne**, avec des réallocations sans marge : sur les pages lourdes (Énergie, Appareils) la mémoire libre tombait à ~22 Ko et déclenchait un **redémarrage de sécurité**. Elles sont désormais assemblées en **PSRAM** et servies par tranches
- Mémoire libre en fonctionnement : **~72 Ko → ~120 Ko**
- 10 pages concernées : Énergie, Appareils, Config appareils, fiche appareil, tableau de bord, LoRa (liste et config), gestionnaire de fichiers, thermostats
- **Surveillance mémoire** : le tunnel n'est plus coupé sur le simple pic de démarrage (période de grâce après le boot, et coupure uniquement si la mémoire reste durablement basse)

### MQTT
- **Correction d'une boucle de redémarrage** : un port erroné pointant vers un serveur web (typiquement **8123** = Home Assistant, ou 80) mettait la box en redémarrage permanent, **sans aucun message d'erreur**. La box vérifie désormais que la cible répond bien en MQTT avant de s'y connecter, et affiche la cause en clair
- Les identifiants ne sont **jamais transmis** à un serveur qui n'est pas un broker MQTT

### Accès distant (tunnel)
- **Activation par code réparée** : le certificat racine embarqué était corrompu, toute activation échouait en `HTTP -1`. Prise en charge de la nouvelle chaîne de certification Let's Encrypt
- Correction de **pages tronquées ou dupliquées** en accès distant (la réponse relayée n'annonçait plus sa longueur)
- Respect du protocole WebSocket sur les gros envois fragmentés — plus de page corrompue sous charge
- **File d'attente** au lieu d'un refus « serveur occupé », qui cassait le chargement de certaines pages
- Assets statiques **versionnés** : fin des bibliothèques périmées conservées en cache après une mise à jour

### Interface
- Correction du **menu dupliqué en bas de page** et des **menus déroulants inopérants** en accès distant
- Ajout du **doctype HTML5** sur toutes les pages : elles s'affichaient en mode de compatibilité, ce qui perturbait la mise en page et le fonctionnement des menus
- **Config Tunnel** : un **seul** interrupteur d'activation (il y en avait deux), les deux méthodes de configuration restant disponibles
- Nouvel outil de **lecture d'attribut à la demande** côté Zigbee (Config → Zigbee)
- Assistant d'appairage : passage à l'étape suivante fiabilisé

### Règles
- Nouveau champ **propriété** sur les conditions portant sur **STGE** (#31) : comparer un état précis (contact sec, organe de coupure, surtension, dépassement de puissance, tarif en cours…) au lieu du mot d'état entier, avec les libellés correspondants proposés dans l'éditeur

### Correctifs
- **Valeurs signées** (#34) : les grandeurs négatives s'affichaient en positif géant (65508 W au lieu de −28 W pour la puissance active ; idem facteur de puissance)
- **Attributs numériques génériques** (#37) : les clusters sans traitement dédié publiaient une chaîne hexadécimale brute, que Home Assistant interprétait en notation scientifique (300 hPa au lieu de 994)
- **STGE jamais publié en MQTT** (#36) : l'entité restait indéfiniment indisponible
- **CSRF** (#32, #33) : l'accès distant hors tunnel (DynDNS + NAT, reverse proxy, VPN, domaine perso) était rejeté en 403 — création de règles et mise à jour du firmware bloquées
- **Export CSV puissance** (#30) : la fenêtre 24 h glissante ne correspondait pas à celle du graphe
- **Thermostat** : le forçage manuel (Auto / Marche / Arrêt) était perdu à chaque redémarrage
- Un appareil appairé **à chaud** restait invisible pour certains traitements (mode Linky bloqué à 0 sur un ZLinky fraîchement appairé) ; un appareil supprimé pouvait laisser une référence invalide
- Chaque appareil LoRa dispose désormais d'une **adresse propre** : la mise à jour temps réel ne concernait auparavant que le premier de la liste
- **Page Énergie** : génération de l'historique de puissance **275 ms → ~60 ms**

### Nouveaux appareils / templates
- **NodOn SEM-4-1-00** (module de mesure : tension, intensité, puissances, facteur de puissance)
- **NodOn STPH-4-1-00** (température, humidité, batterie)

### Build / maintenance
- **Dépendances épinglées** (plate-forme ESP32 et bibliothèques du serveur web) : compilations reproductibles, plus de montée de version involontaire
- Documentation du protocole radio LoRa mise à jour (`recepteur/PROTOCOLE_LORA.md`)

## v2.21

### Thermostat virtuel (nouvelle fonctionnalité majeure)
- Régulation multi-zone découplant le **capteur de température** de l'**actionneur** piloté : la box joue le rôle de régulateur
- Actionneurs supportés : **prise/relais on/off** (cluster 0006), **climatiseur / thermostat HVAC** (cluster 0201, modes HEAT/COOL/OFF), **radiateur fil pilote** — pilotage par les actions du template
- **Plusieurs prises** par zone (commandées en parallèle)
- **Clim réversible** : actions Chaud / Froid / Arrêt distinctes, choix du mode Chaud/Froid directement sur la vignette
- Régulation **TPI** (PWM lent) pour les charges tout-ou-rien ; **hystérésis** pour les appareils pilotés par action (évite les commandes répétées / bips)
- Capteur de **présence** + capteurs d'**ouverture** (porte/fenêtre) par zone, avec inhibition de la régulation
- **Hors-gel** (sécurité + mode bascule), **forçage** marche/arrêt/auto, protection anti-court-cycle
- Modes de fonctionnement : **toujours / plages horaires / tarif Linky** (multi-périodes Base, HC-HP, EJP, Tempo)
- Vignettes en **cadran circulaire** (jauge SVG) avec animation directionnelle de l'écart consigne↔température ; état réel reflété via le System Mode HVAC
- Pages dédiées : configuration (Config → Thermostat) et visuel temps réel (Mesures → Thermostat), navigation par glissement

### Corrections Zigbee (bind / reporting)
- **Bind** : les clusters du champ `bind` des templates sont lus en **décimal** ; le parseur accepte désormais `;`, `,` et l'espace comme séparateurs (un mélange hexa/virgule empêchait le bind du cluster HVAC 0x0201 → aucun report)
- **Configure Reporting** : le *reportable change* des attributs **int16 (0x29)** est désormais envoyé sur **2 octets** (température, consignes) — auparavant tronqué à 1 octet → report **rejeté** par l'appareil
- Lecture de la **température locale HVAC** (cluster 0201 attribut 0) en plus du cluster 0402

### Performances & stabilité (accès distant via tunnel)
- Correction de **reboots watchdog** par épuisement du heap interne : limitation **adaptative** de la concurrence du tunnel selon le heap + plancher de sécurité
- Envoi des grosses réponses WebSocket en **fragments** (avec traitement des pings entre fragments) → fin des déconnexions du tunnel sur les pages volumineuses
- **Menu commun externalisé** (`/menu.js`, mis en cache navigateur) au lieu d'être réinjecté dans chaque page (~29 Ko/page économisés)
- Pop-ups d'aide de la page Énergie **externalisés** et chargés à la demande
- Requêtes AJAX de la page Énergie **échelonnées** (évite la saturation du tunnel)

### Interface
- Spinner de chargement **limité à la navigation** entre pages (plus sur les uploads de mise à jour ni les exports CSV)
- Correction du **positionnement des pop-ups sur mobile** (toujours visibles quel que soit le défilement)
- **Export CSV** des graphes « Puissance apparente » et « Usage d'électricité » (format Excel FR, données du tooltip incluses)

### Correctifs
- Correction d'un **crash (Guru Meditation)** à l'authentification lorsqu'un appareil de production était configuré mais absent des appareils

### Nouveaux appareils / templates
- Support du climatiseur **IRB-4-1-00** (cluster 0201 : HEAT/COOL/OFF/AUTO/FAN_ONLY/DRY)
- Modules Tuya : **irrigation** et **présence**

## v2.20

### Moteur de règles — refonte complète
- Nouveau moteur de règles complet avec évaluation automatique (timer ou événement)
- **9 types de conditions** :
  - `device` — comparaison d'un attribut Zigbee à un seuil, avec affichage de la valeur actuelle
  - `device_compare` — comparaison entre deux appareils Zigbee avec offset optionnel et affichage des valeurs actuelles
  - `time` — heure précise (HH:MM)
  - `time_range` — plage horaire (supporte le passage à minuit)
  - `weekday` — jour(s) de semaine (lundi–dimanche)
  - `date` — date précise, récurrente (ignorer année) ou ponctuelle
  - `datetime` — date et heure combinées
  - `day` — jour du mois (1–31)
  - `month` — mois (1–12)
- **Logique combinatoire** : chaînage ET / OU entre conditions avec évaluation court-circuit
- **3 types d'actions** :
  - `device` — envoyer une commande template à un appareil Zigbee
  - `dynamic` — lire la valeur d'un capteur source, appliquer un calcul linéaire (coefficient × valeur + offset), envoyer le résultat à un actionneur cible
  - `notification` — notification interne avec variables dynamiques (`{rule}`, `{date}`, `{value}`, `{device}`, `{threshold}`, `{value_N}`, `{device_N}`)
- **Actions SINON** : exécutées lors de la transition VRAI → FAUX (même types que les actions SI)
- **Options d'évaluation** :
  - Durée de maintien (conditions vraies en continu pendant N minutes)
  - Mode une seule fois / répété
  - Intervalle minimum entre exécutions (mode répété)
  - Limite d'exécutions par jour (max/jour)
- **Migration automatique** des anciennes `timeRanges` en conditions `time_range` + `weekday` au chargement
- Rétrocompatibilité backend pour l'ancien type d'action `onoff`
- Interface web complète : éditeur de règles avec sélection dynamique des devices/clusters/attributs, résumé en temps réel, labels en français avec accord grammatical (inférieur(e), supérieur(e))
- Documentation complète : `RULES.md`

### Sécurité
- **Protection CSRF** sur les requêtes POST : vérification du header `Origin`/`Referer` (IPs locales, mDNS, tunnel autorisés)
- **Certificat TLS Let's Encrypt** (ISRG Root X1) embarqué en PROGMEM pour les connexions HTTPS sortantes — remplace `setInsecure()`
- Remplacement systématique de `sprintf` → `snprintf` et `strcpy` → `strlcpy` pour prévenir les dépassements de buffer

### Optimisation mémoire — migration PSRAM
- `PsramAllocator` étendu avec aliases : `PsString`, `PsVector<T>`, `PsUnorderedMap<V>`, `PsStringHash`
- Type `DeviceList` (vecteur de devices en PSRAM) remplace `std::vector<DeviceData*>` partout
- `TemplateCache` : map des templates parsés migré en PSRAM
- `NotificationManager` : vecteur de notifications migré en PSRAM
- Variables globales temporelles (`FormattedDate`, `Hour`, `Day`, `Month`, `Year`, `Minute`, `Yesterday`) changées de `String` en `char[]` — réduit la fragmentation heap

### Écriture atomique des fichiers JSON
- Nouvelle fonction `atomicWriteJson()` : écriture dans un fichier `.tmp` puis renommage — protège contre la corruption en cas de coupure ou crash
- Utilisée par `energyHistory`, `notificationManager` et les sauvegardes de configuration
- Protection mutex (`file_Mutex`) ajoutée dans les opérations `SPIFFS_ini`

### Divers
- Suppression du support Marstek (config, menu, code)
- Mise à jour du template device `81.json`
- Nettoyage de `data/firmware.tar` (remplacé par `data/web.tar`)

---

## v2.19

### Tunnel reverse proxy
- Reconnexion rapide du WebSocket (3s au lieu de 10s)
- Heartbeat plus fréquent (15s au lieu de 30s) pour maintenir la connexion
- Timeout des slots augmenté à 30s pour les requêtes longues
- Nettoyage propre de l'ancien tunnel avant reconnexion WiFi
- Dimensionnement dynamique du buffer JSON selon la taille du message recu
- Appel `_ws.loop()` après les gros envois (>10KB) pour traiter les pings immédiatement
- Log amélioré en cas de déconnexion (heap, uptime)
- Envoi de notifications push via le tunnel (`sendNotification`)

### Upload OTA et mise à jour via tunnel
- Upload OTA chunké en base64 pour les mises à jour de devices via tunnel (contourne la limite de taille WebSocket)
- Upload firmware (.bin) et restore (.tar) chunkés via tunnel avec endpoints `/restoreInit`, `/restoreChunk`, `/restoreFinish` et `/fwUpdateInit`, `/fwUpdateChunk`, `/fwUpdateFinish`
- Décompression gzip côté navigateur avant envoi (`.tar.gz`)
- Acceptation des fichiers `.bin` en plus de `.tar` / `.tar.gz` sur la page de mise à jour
- Upload firmware direct en local via `/doUpdate`

### Gestion mémoire (watchdog)
- Watchdog mémoire à 3 paliers avec confirmation temporelle (5s sous seuil) :
  - < 80KB pendant 5s : arrêt du tunnel (libère ~15-20KB SSL)
  - < 60KB pendant 5s : déconnexion MQTT (libère ~10-15KB SSL)
  - < 40KB : reboot de sécurité immédiat
- Relance automatique du tunnel et MQTT quand le heap remonte au-dessus de 120KB (hystérésis)
- Cooldown de 60s entre les actions du watchdog pour éviter le flapping
- Heap guard lors de la reconnexion WiFi : si heap < 50KB, MQTT et tunnel sont différés

### Reconnexion WiFi
- `initWiFiServices()` supporte les reconnexions (distinction first init / reconnect)
- mDNS relancé proprement (`MDNS.end()` avant `MDNS.begin()`)
- Callbacks MQTT et timer créés une seule fois (première init)
- NTP, serveur web, Marstek initialisés uniquement au premier démarrage
- Suppression du double `connectToMqtt()` dans le callback WiFi (géré par `initWiFiServices`)
- Logs avec heap avant/après pour diagnostiquer les fuites mémoire

### Injection / autoconsommation (PAPP)
- Synchronisation PAPP/URMS/IRMS par timestamps au lieu d'un compteur arbitraire
- Gestion du burst ordering : si URMS/IRMS arrive dans les 15s, considéré comme même burst
- Timeout de sécurité de 2 minutes si URMS/IRMS ne se synchronise pas
- Jauge soutirée affiche 0 quand PAPP est négatif (injection en cours)
- Jauge injectée utilise la dernière valeur de `powerHistory` au lieu de l'index SINSTI
- RAZ automatique de la jauge injection quand PAPP redevient positif (`wasInjecting`)
- Support PAPP négatif direct (pas seulement PAPP==0)
- Valeur de consommation dans powerHistory forcée à 0 pendant l'injection

### Graphique énergie
- Correction de la double négation pour la production dans les configurations 2 Linky (la valeur est déjà négative depuis `handleAttribute1`)

### Interface web
- Page "Mesures des appareils" : réécriture en streaming (`AsyncResponseStream`) au lieu de concaténation String (réduit la consommation mémoire)
- Remplacement des icônes SVG `?` par des `<span>` CSS légers sur la page énergie (économie ~3KB de Flash)
- Réécriture et simplification des textes d'aide (popups) de la page énergie Linky
- Ajout du favicon sur toutes les pages (header, header graph, login)
- Affichage RSSI WiFi et TX Power sur la page réseau
- Affichage de la version firmware sur la page de login
- Noms de devices dans les messages d'erreur Zigbee (alias si disponible, sinon IEEE)

### Notifications
- Dimensionnement dynamique du JSON pour `saveToFile`, `loadFromFile` et `toJson` (proportionnel au nombre de notifications, évite les dépassements)
- Callback push configurable (`setPushCallback`) pour relayer les notifications via le tunnel

### Alertes
- Fenêtre de déclenchement élargie (plage de minutes au lieu d'une minute exacte) pour les checks quotidiens, évitant les ratés si la boucle ne tombe pas pile sur la minute
- Logs de diagnostic pour le résumé quotidien et les changements de jour

### Divers
- Reset usine désactive aussi la sécurité HTTP (permet de récupérer l'accès si mot de passe oublié)
- `WiFiEspAT` ajouté à `lib_ignore` dans platformio.ini pour éviter les conflits de compilation
- Flag de build `USE_ENERGY_V2`
