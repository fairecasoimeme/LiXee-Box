# Système de règles — Guide complet

Le moteur de règles permet d'automatiser des actions sur les appareils (Zigbee, IP) en réponse à des conditions mesurées (capteurs, compteur Linky, heure, soleil, calendrier). Chaque règle est évaluée périodiquement (mode **timer**) ou à chaque mise à jour d'un attribut spécifique (mode **événement**).

---

## Table des matières

1. [Structure d'une règle](#1-structure-dune-règle)
2. [Déclencheur (Trigger)](#2-déclencheur-trigger)
3. [Conditions](#3-conditions)
4. [Logique entre conditions (ET / OU)](#4-logique-entre-conditions-et--ou)
5. [Options d'évaluation](#5-options-dévaluation)
6. [Actions (SI)](#6-actions-si)
7. [Actions contraires (SINON)](#7-actions-contraires-sinon)
8. [Variables dans les notifications](#8-variables-dans-les-notifications)
9. [Exemples complets](#9-exemples-complets)
10. [Cas avancés](#10-cas-avancés)

---

## 1. Structure d'une règle

| Champ | Description |
|---|---|
| **Nom** | Identifiant unique de la règle |
| **Activée** | Case à cocher pour activer/désactiver sans supprimer |
| **Déclencheur** | Quand la règle est évaluée (timer ou événement) |
| **Conditions** | Liste de critères à satisfaire (ET/OU) |
| **Durée de maintien** | Nombre de minutes pendant lesquelles les conditions doivent rester vraies avant d'exécuter les actions |
| **Mode d'exécution** | Une seule fois / Répété à chaque évaluation |
| **Intervalle min** | Pause minimale entre deux exécutions (mode répété uniquement) |
| **Max/jour** | Nombre maximal d'exécutions par journée (0 = illimité) |
| **Actions SI** | Ce qui se passe quand les conditions sont vraies |
| **Actions SINON** | Ce qui se passe quand les conditions redeviennent fausses |

---

## 2. Déclencheur (Trigger)

### Mode Timer
La règle est évaluée automatiquement à intervalles réguliers par le firmware (toutes les ~30 secondes). C'est le mode par défaut, adapté aux règles continues basées sur des seuils.

**Exemple :** Vérifier toutes les 30 s si la température dépasse 25 °C.

### Mode Événement
La règle est évaluée **uniquement** quand un attribut précis d'un appareil est mis à jour. Ce mode est plus réactif et économe en CPU.

**Configuration requise :**
- Appareil source (Zigbee ou IP)
- Cluster (ex : `0x0402 - Temperature`)
- Attribut (ex : `Température mesurée`)

**Exemple :** Déclencher immédiatement à la réception d'une nouvelle mesure de température du capteur salon.

> **Conseil :** Préférez le mode événement pour des réactions immédiates (détection de présence, ouverture de porte). Utilisez le mode timer pour surveiller des grandeurs qui changent lentement (température ambiante, énergie).

### Mode Variable
La règle est évaluée à chaque changement d'une **variable virtuelle** (page *Config › Variables*), ou à chaque appui si c'est un bouton. Le changement peut venir de la page, d'une autre règle, d'un groupe d'actions, de l'IA (MCP), de Matter ou de MQTT.

```json
"trigger": { "mode": "var", "var": "Sonnette" }
```

Garde anti-boucle : une variable qui change plus de 10 fois en une seconde (une règle qui modifie la variable qui la déclenche) suspend ses règles pendant 30 s.

---

## 3. Conditions

Plusieurs types de conditions peuvent être combinés dans une même règle.

### 3.1 Appareil (`device`)

Compare la valeur actuelle d'un attribut d'un appareil (Zigbee ou IP) à une valeur seuil.

| Champ | Description |
|---|---|
| **Appareil** | Sélectionner parmi les appareils Zigbee appairés et les appareils IP (alias ou modèle) |
| **Cluster** | Groupe fonctionnel Zigbee (ex : `0x0402 Temperature`) |
| **Attribut** | Grandeur mesurée (ex : `Température mesurée`) |
| **Opérateur** | `==` `!=` `<` `<=` `>` `>=` |
| **Valeur** | Seuil de comparaison (en unité réelle après application du coefficient), ou une variable virtuelle : `{var:Nom}` (à partir de la v3.6, voir 3.10) |

La valeur actuelle est affichée en vert sous le sélecteur d'attribut pour faciliter le paramétrage.

**Le coefficient du template est automatiquement appliqué** (ex : valeur brute Zigbee `09C4` hex → 2500 → ×0.01 = 25,00 °C).

**Exemples :**
```
Capteur salon - Température mesurée  >  25     → déclenche si température > 25 °C
Capteur cave  - Humidité             >= 80     → déclenche si humidité ≥ 80 %
Capteur porte - IAS Zone             == 1      → déclenche si la porte est ouverte
Prise connectée - Puissance active   >  2000   → déclenche si puissance > 2000 W
```

---

### 3.2 Comparer 2 appareils (`device_compare`)

Compare la valeur d'un premier appareil à celle d'un second, avec un offset optionnel.

| Champ | Description |
|---|---|
| **Appareil 1** | Premier capteur (valeur de gauche) |
| **Cluster / Attribut 1** | Attribut à lire sur l'appareil 1 |
| **Opérateur** | `>` `>=` `<` `<=` `==` `!=` |
| **Offset** | Valeur ajoutée à la valeur de l'appareil 2 avant comparaison (peut être négatif) |
| **Appareil 2** | Second capteur (valeur de référence) |
| **Cluster / Attribut 2** | Attribut à lire sur l'appareil 2 |

**Formule évaluée :** `valeur1  OP  (valeur2 + offset)`

La valeur actuelle de chaque appareil est affichée sous chaque sélecteur d'attribut.

**Exemples :**
```
Temp. salon > Temp. extérieur              → salon plus chaud que l'extérieur
Temp. salon > Temp. extérieur + 5         → salon au moins 5 °C plus chaud
Puissance circuit A > Puissance circuit B  → circuit A consomme plus
Humidité chambre > Humidité couloir + 10  → chambre beaucoup plus humide
```

---

### 3.2 bis Énergie (compteur) (`energy`)

Compare une grandeur du compteur Linky (ZLinky), ou un cumul calculé par la box, à une valeur.

| Champ | Description |
|---|---|
| **Grandeur** | Voir le tableau ci-dessous |
| **Opérateur** | `==` `!=` `<` `<=` `>` `>=` ; `==` et `!=` seulement pour le tarif en cours |
| **Valeur** | Seuil, dans l'unité indiquée à côté de la grandeur |

| Grandeur | Clé (`metric`) | Unité |
|---|---|---|
| Puissance soutirée / injectée | `power_va` / `inj_va` | VA |
| Puissance phase 1, 2, 3 | `phase1_va`, `phase2_va`, `phase3_va` | VA |
| Tension phase 1, 2, 3 | `voltage1`, `voltage2`, `voltage3` | V |
| Dépassement de puissance | `overload` | 0 non, 1 oui |
| Tarif en cours | `tariff` | texte (ex : `HP BLEU`) |
| Prix du kWh en cours | `tariff_price` | €/kWh |
| Couleur Tempo du jour / de demain | `tempo_today` / `tempo_tomorrow` | 0 inconnu, 1 bleu, 2 blanc, 3 rouge |
| Consommation / coût / production du jour | `wh_today` / `eur_today` / `prod_today` | Wh / € / Wh |
| Consommation / coût de la veille | `wh_yesterday` / `eur_yesterday` | Wh / € |
| Consommation / coût du mois | `wh_month` / `eur_month` | Wh / € |
| Consommation / coût de l'année | `wh_year` / `eur_year` | Wh / € |

**Bon à savoir :**
- Puissances et tensions : la condition est fausse si le ZLinky n'émet plus (valeur périmée)
- Le tarif en cours se compare comme un texte, sans tenir compte des majuscules ni des espaces en trop. Tarif et prix du kWh sont faux tant que le tarif n'est pas identifié (juste après le démarrage)
- Le mois suit le cycle de facturation (**Jour de relevé de la facture**, page **Config → Énergie**)

**Exemples :**
```
{"type":"energy","metric":"power_va","operator":">","value":"6000"}     → plus de 6000 VA soutirés
{"type":"energy","metric":"tempo_tomorrow","operator":"==","value":"3"} → demain est un jour rouge
{"type":"energy","metric":"eur_month","operator":">=","value":"80"}     → 80 € dépensés ce mois-ci
```

---

### 3.3 Heure précise (`time`)

Compare l'heure courante (HH:MM) à une heure définie.

| Opérateur | Signification |
|---|---|
| `==` | Exactement à cette heure (à la minute près) |
| `!=` | À toute heure sauf celle-ci |
| `<` | Avant cette heure |
| `<=` | Avant ou à cette heure |
| `>` | Après cette heure |
| `>=` | À partir de cette heure |

**Exemples :**
```
Heure >= 08:00   → la matinée a commencé
Heure <  22:00   → avant 22h
Heure == 07:30   → pile à 7h30 (recommandé avec mode événement ou répété)
```

---

### 3.3 bis Soleil (`sun`)

Vrai par rapport au lever ou au coucher du soleil du jour, avec un décalage en minutes. Le calcul se fait dans la box (algorithme du Nautical Almanac, à une ou deux minutes près), sans internet, à partir de la **position de la box** saisie dans **Système → Horloge**. Sans position, la condition n'est jamais vraie.

| Champ | Valeur |
|---|---|
| `value` | `rise` (lever) ou `set` (coucher) |
| `value2` | décalage en minutes : `30` (après), `-15` (avant), `0` |
| `operator` | comme `time` : `==` à la minute, `>=` à partir de, `<` avant... |

**Exemples :**
```
{"type":"sun","value":"set","value2":"30","operator":"=="}    → 30 min après le coucher
{"type":"sun","value":"rise","value2":"-15","operator":">="}  → à partir d'un quart d'heure avant le lever
```
Une heure cible hors de la journée (coucher + 8 h passé minuit) n'est pas vraie ce jour-là.

---

### 3.4 Plage horaire (`time_range`)

Vérifie si l'heure courante est dans une plage définie.

| Champ | Description |
|---|---|
| **Heure début** | Début de la plage (HH:MM) |
| **Heure fin** | Fin de la plage (HH:MM) |
| **Opérateur** | `dans la plage` ou `hors de la plage` |

> **Plage à cheval sur minuit** : Si l'heure de début est **après** l'heure de fin (ex : `22:00` → `06:00`), la plage englobe minuit automatiquement.

**Exemples :**
```
08:00 → 22:00  dans la plage   → heures diurnes
22:00 → 07:00  dans la plage   → heures nocturnes (traverse minuit)
12:00 → 14:00  hors de la plage → en dehors de la pause déjeuner
```

---

### 3.5 Jour de semaine (`weekday`)

Sélectionnez un ou plusieurs jours (lundi = 1, dimanche = 7).

- **Opérateur `in`** : le jour courant est dans la liste sélectionnée
- **Opérateur `not_in`** : le jour courant n'est pas dans la liste

**Exemples :**
```
Lundi, Mardi, Mercredi, Jeudi, Vendredi  →  en semaine
Samedi, Dimanche                          →  le week-end
Lundi uniquement                          →  début de semaine
```

---

### 3.6 Date (`date`)

Compare la date courante à une date précise (récurrente ou ponctuelle).

| Option | Description |
|---|---|
| **Récurrent** (case cochée) | Ignorer l'année → condition vraie tous les ans à cette date |
| **Ponctuel** (case décochée) | L'année est prise en compte |

| Opérateur | Signification |
|---|---|
| `==` | Ce jour précis |
| `!=` | Tout sauf ce jour |
| `<` | Avant cette date |
| `>` | Après cette date |

**Exemples :**
```
25/12  ==  récurrent   → chaque 25 décembre
01/07/2025  >=          → à partir du 1er juillet 2025
31/10  ==  récurrent   → chaque Halloween
```

---

### 3.7 Date et heure (`datetime`)

Combine une date et une heure pour un point précis dans le temps. Utile pour des automatisations ponctuelles.

| Opérateur | Signification |
|---|---|
| `==` | Exactement à ce moment (à la minute) |
| `<` | Avant ce moment |
| `>` | Après ce moment |

**Exemple :**
```
01/01/2026 00:00  ==   → bonne année ! (avec mode répété désactivé)
15/08/2025 08:00  >=   → à partir du 15 août 2025 matin
```

---

### 3.8 Jour du mois (`day`)

Compare le numéro du jour (1–31) au jour courant.

**Exemples :**
```
Jour == 1    → le 1er de chaque mois
Jour >= 15   → deuxième quinzaine
```

---

### 3.9 Mois (`month`)

Compare le mois courant (1 = janvier, 12 = décembre).

**Exemples :**
```
Mois == 12   → décembre
Mois >= 6 ET Mois <= 8   → été (juin, juillet, août)
```

---

### 3.10 Variable (`variable`)
Compare la valeur d'une variable virtuelle (page *Config › Variables*).

| Type de variable | Opérateurs | Valeur |
|---|---|---|
| Interrupteur | `==`, `!=` | `1` (activé) ou `0` (désactivé) |
| Nombre | `==`, `!=`, `<`, `<=`, `>`, `>=` | nombre |
| Liste | `==`, `!=` | un des choix (insensible à la casse) |
| Texte | `==`, `!=` | texte |

```json
{ "type": "variable", "var": "Mode maison", "operator": "==", "value": "Absent", "logic": "AND" }
```

Un bouton n'a pas de valeur : il sert de déclencheur (mode `var`), pas de condition.

**Comparer à une variable** (à partir de la v3.6) : la valeur d'une condition *Appareil*, *Énergie* ou *Variable* peut être `{var:Nom}`. La condition compare alors avec la valeur de la variable au moment de l'évaluation :

```json
{ "type": "device", "IEEE": "00158D0001234567", "cluster": 1026, "attribute": 0, "operator": "<", "value": "{var:Consigne}", "logic": "AND" }
```

- `{var:Nom}` doit être seul dans le champ (pas de calcul ni de texte autour).
- Une variable *Texte* remplie avec `{value}` contient la valeur affichée (« 21.53°C ») : elle est comparée sous cette forme, sans tenir compte de l'unité.
- Si la variable n'existe pas ou est un bouton, la condition est fausse, même avec `!=`.

---

## 4. Logique entre conditions (ET / OU)

Chaque condition après la première est précédée d'un séparateur logique :

- **ET (AND)** : toutes les conditions doivent être vraies simultanément
- **OU (OR)** : il suffit qu'une condition soit vraie

Les conditions sont évaluées **de gauche à droite** avec court-circuit :
- Un `AND` faux arrête immédiatement l'évaluation (résultat = faux)
- Un `OR` vrai arrête immédiatement l'évaluation (résultat = vrai)

**Exemple — Chauffage nocturne week-end :**
```
Température salon  <   18 °C
    ET
Plage horaire  22:00 → 08:00  dans la plage
    ET
Jour de semaine  Samedi, Dimanche
```

**Exemple — Alerte chaleur ou humidité excessive :**
```
Température chambre  >  28 °C
    OU
Humidité chambre    >  85 %
```

---

## 5. Options d'évaluation

### Durée de maintien (minutes)

Les conditions doivent rester vraies **en continu** pendant cette durée avant que les actions soient exécutées. Cela évite les faux déclenchements sur des pics transitoires.

```
Durée = 5 min + Température > 25 °C
→ Le chauffage ne se déclenche que si la température reste > 25 °C pendant 5 minutes
```

### Mode d'exécution

| Mode | Comportement |
|---|---|
| **Une seule fois** | Les actions SI sont exécutées une seule fois à la transition FAUX→VRAI. Les actions SINON sont exécutées une seule fois à la transition VRAI→FAUX. |
| **Répété** | Les actions SI sont ré-exécutées à chaque cycle d'évaluation tant que les conditions restent vraies. |

### Intervalle minimum entre exécutions (mode répété uniquement)

Définit une pause minimale en minutes entre deux exécutions successives. Évite de spammer des commandes ou des notifications.

```
Mode répété + Intervalle min = 30 min
→ Les actions sont exécutées au plus une fois toutes les 30 minutes
```

### Max/jour

Limite le nombre total d'exécutions sur une journée calendaire (remise à zéro à minuit).

```
Max/jour = 3
→ Les actions ne seront déclenchées que 3 fois au maximum dans la journée
```

---

## 6. Actions (SI)

Les actions SI s'exécutent lorsque toutes les conditions sont vérifiées.

### 6.1 Appareil (`device`)

Envoie une commande prédéfinie à un appareil (Zigbee ou IP), en utilisant les actions disponibles dans son template.

| Champ | Description |
|---|---|
| **Appareil** | Appareil cible |
| **Action** | Commande du template (ex : `ON`, `OFF`, `SetLevel`, `SetPoint`) |
| **Endpoint** | Endpoint Zigbee (défaut : 1) |
| **Position** | Pour l'action **Position** d'un volet uniquement : position de 0 à 100 % (sans position, rien n'est envoyé) |

**Exemples :**
```
Volet salon     → Ouvrir
Volet chambre   → Position 30 %
Ampoule bureau  → OFF
Thermostat      → SetPoint (température consigne)
Prise connectée → OFF
```

---

### 6.2 Valeur dynamique (`dynamic`)

Lit la valeur d'un appareil source, applique un calcul linéaire (`coeff × valeur + offset`), puis envoie le résultat à un appareil cible. Idéal pour transmettre une mesure d'un capteur vers un actionneur.

| Champ | Description |
|---|---|
| **Appareil source** | Appareil dont on lit la valeur |
| **Cluster source** | Cluster de l'attribut source |
| **Attribut source** | Attribut à lire |
| **Coefficient** | Multiplicateur (défaut : 1.0) |
| **Offset** | Valeur ajoutée après multiplication (défaut : 0) |
| **Appareil cible** | Appareil qui reçoit la commande |
| **Action cible** | Commande du template de l'appareil cible |
| **Endpoint** | Endpoint Zigbee de l'appareil cible |

**Formule :** `résultat = round(valeur_source × coefficient + offset)`

**Exemples :**

*Transmettre directement la consigne de température d'un capteur à un thermostat :*
```
Source : Capteur extérieur → Température mesurée
Coeff = 1.0  |  Offset = 0
Cible : Thermostat salon → SetPoint
→ La consigne du thermostat suit la température extérieure
```

*Convertir des watts en pourcentage pour un variateur :*
```
Source : Compteur solaire → Puissance active  (0–3000 W)
Coeff = 0.033  |  Offset = 0
Cible : Variateur → SetLevel  (0–100 %)
→ 1500 W → niveau 50 %
```

*Décaler une consigne de +2 degrés :*
```
Source : Capteur chambre → Température mesurée
Coeff = 1.0  |  Offset = 2
Cible : Thermostat chambre → SetPoint
→ Consigne = température lue + 2 °C
```

---

### 6.3 Notification (`notification`)

Envoie une notification interne avec un titre et un message. Les [variables dynamiques](#8-variables-dans-les-notifications) sont substituées au moment de l'envoi.

| Champ | Description |
|---|---|
| **Titre** | Titre de la notification (supporte les variables) |
| **Message** | Corps du message (supporte les variables) |

Les valeurs actuelles des capteurs impliqués dans les conditions sont automatiquement ajoutées en pied de notification. Si plusieurs conditions portent sur la même donnée, sa valeur n'y figure qu'une fois (à partir de la v3.6).

---

### 6.4 Groupe d'actions (`actiongroup`)

*À partir de la v2.23.*

Déclenche un **groupe d'actions** entier : toutes les actions du groupe sont exécutées, comme lors d'un clic sur son bouton en haut de la page **Appareils → Synthèse**. Idéal pour réutiliser un même scénario (« Fermeture des volets », « Absence »…) dans plusieurs règles sans ressaisir ses actions.

| Champ | Description |
|---|---|
| **Groupe** | Groupe d'actions à déclencher, choisi dans la liste des groupes créés dans **Config → Groupes d'actions** |

**Exemples :**
```
Groupe d'actions → Fermeture des volets
Groupe d'actions → Absence
```

**Bon à savoir :**
- Le groupe est désigné par son **nom** (champ `actionName` dans `rules.json`) : supprimer ou réordonner un autre groupe ne change rien à la règle. En revanche, **renommer** le groupe oblige à le resélectionner dans la règle
- Un groupe **désactivé** ou **supprimé** n'est pas exécuté
- Un groupe ne peut pas en déclencher un autre : l'imbrication est refusée, pour éviter une boucle infinie
- Utilisable aussi en **action SINON**
- Le résumé de la règle affiche « déclencher le groupe d'actions *Nom* »

**Format JSON :**
```json
{ "type": "actiongroup", "actionName": "Fermeture des volets" }
```

### 6.5 Écrire un attribut (`write`)

*À partir de la v3.4.*

Écrit une valeur dans un attribut d'un appareil, comme le bouton **Écrire** de sa fiche : réglage d'un appareil Zigbee, datapoint Tuya, ou valeur réglable d'un appareil IP (courant de charge d'un chargeur go-e...).

| Champ | Description |
|---|---|
| **Appareil** | Appareil Zigbee ou IP |
| **Valeur réglable** | Une des valeurs que la fiche de l'appareil permet d'écrire (modèle : `writable`), ou **Autre attribut (avancé)** |
| **Valeur** | Valeur à écrire, dans l'unité affichée pour une valeur réglable (le coefficient du modèle est appliqué) |
| **Avancé** | Endpoint (0 : celui qui porte le cluster), cluster et attribut (hexadécimal), type ZCL, code fabricant ; valeur brute. Cluster `EF00` : datapoint Tuya, attribut = numéro de DP, type = type de DP |

**Exemples :**
```
Écrire un attribut → go-e Charger → Courant de charge = 10 A
Écrire un attribut → Volet cuisine → avancé : cluster 0102, attribut 0017, bitmap8, valeur 1 (moteur inversé)
```

**Bon à savoir :**
- Zigbee : trame d'écriture d'attribut (ZiGate `0x0110`), cadencée comme les autres actions radio
- Appareil IP : appel de l'URL `set` de la valeur dans son modèle (`IP_DEVICES.md` §17)
- Une valeur non réglable sur un appareil IP, ou incompatible avec le type choisi, est refusée et journalisée
- Utilisable aussi en **action SINON**
- Le résumé affiche « écrire *10 A* dans *Courant de charge* sur *Appareil* »

**Format JSON :**
```json
{ "type": "write", "IEEE": "0AD60253A79976EA", "endpoint": 0, "cluster": 65296, "attribute": 2, "zclType": 32, "mfr": 0, "value": "10" }
```
Cluster et attribut sont en décimal ; `value` est la valeur brute (valeur affichée ÷ coefficient).

### 6.6 LED de la box (`led`)

*À partir de la v3.2, LiXee-Box Pro uniquement.*

Commande la LED RGB d'état de la LiXee-Box Pro. Ce type n'est proposé que sur une box qui a cette LED.

| Champ | Description |
|---|---|
| **LED** | Allumer, Clignoter, Respiration, Éteindre |
| **Couleur** | Couleur de la LED |
| **Luminosité %** | 1 à 100 (défaut : 30) |
| **Période ms** | Clignoter et Respiration : durée d'un cycle (défaut : 1000 ms, 4000 ms en respiration) |
| **Durée s** | Au bout de ce délai, la LED reprend son état normal ; 0 : elle reste dans cet état jusqu'à une autre commande |

**Bon à savoir :**
- Les indications système (Bluetooth, appairage LoRa) restent prioritaires
- Sur une box sans cette LED, l'action est ignorée et journalisée
- Aussi disponible dans les groupes d'actions et par l'API `/api/led`
- Utilisable aussi en **action SINON**

**Format JSON :**
```json
{ "type": "led", "mode": "blink", "color": "#FF0000", "brightness": 30, "period": 1000, "duration": 60 }
```
`mode` : `on`, `blink`, `breathe` ou `off`.

### 6.7 Requête HTTP (`webhook`)

*À partir de la v3.5.*

Envoie une requête HTTP ou HTTPS vers un autre service : Home Assistant (webhook), ntfy, Jeedom, n8n, IFTTT, un script maison...

| Champ | Description |
|---|---|
| **Modèle** | Pré-remplit les champs : Home Assistant, ntfy, Jeedom ou Personnalisé (tout reste modifiable) |
| **Méthode** | GET, POST, PUT, PATCH ou DELETE |
| **URL** | `http://` ou `https://` (256 caractères au plus) |
| **En-têtes** | Facultatif, un par ligne : `Nom: valeur` (192 caractères au plus) |
| **Corps** | Facultatif (256 caractères au plus) ; ignoré en GET |

**Bon à savoir :**
- Les variables (section 8) sont remplacées dans l'URL (encodées) et dans le corps (échappées si le corps est du JSON). `{ts}` donne l'heure Unix en secondes
- Un corps qui commence par `{` ou `[` part en `application/json`, sinon en texte ; un `Content-Type` donné dans les en-têtes l'emporte
- Le bouton **Tester** envoie la requête tout de suite (`{rule}` vaut alors « test ») et affiche le code HTTP, la durée et le début de la réponse
- L'envoi se fait en tâche de fond (8 requêtes en attente au plus, 8 s de délai) : une URL lente ne retarde pas les autres actions
- Les certificats HTTPS sont vérifiés (magasin de certificats embarqué) : un serveur à certificat auto-signé n'est pas accepté, utilisez `http://` sur le réseau local
- Les en-têtes sont masqués pour l'IA (MCP) : mettez-y les jetons (`Authorization: Bearer ...`) plutôt que dans l'URL. Une règle avec un en-tête se modifie dans l'éditeur de la box, pas par l'IA
- Aussi disponible dans les groupes d'actions (variables `{rule}` = nom du groupe, `{date}`, `{time}`, `{ts}`)
- Derniers envois (code HTTP, erreur) : `GET /api/rules/webhooks`

**Format JSON :**
```json
{ "type": "webhook", "method": "POST", "url": "http://homeassistant.local:8123/api/webhook/lixee-box", "headers": "", "body": "{\"rule\":\"{rule}\",\"device\":\"{device}\",\"value\":\"{value}\"}" }
```

---

### 6.8 Modifier une variable (`variable`)
Change une variable virtuelle. Opérations selon le type :

| Opération | Effet |
|---|---|
| `set` | fixe la valeur (`value` : `1`/`0`, nombre, choix ou texte ; les variables de la section 8, dont `{var:Nom}`, sont remplacées) |
| `on` / `off` / `toggle` | interrupteur : activer, désactiver, basculer |
| `inc` / `dec` | nombre : augmenter ou diminuer d'un pas, ou de `value` |
| `press` | bouton : un appui (déclenche les règles en mode `var`) |

Un nombre est ramené entre son minimum et son maximum et arrondi à son pas ; un choix inconnu d'une liste est refusé.

```json
{ "type": "variable", "var": "Dernier message", "op": "set", "value": "Sonnette à {time}" }
```

Disponible aussi dans les groupes d'actions (`{rule}` = nom du groupe).

---

### 6.9 Thermostat (`thermostat`)
Règle un thermostat virtuel de la box (page Thermostats) :

| Opération | Effet |
|---|---|
| `set` | change la consigne : `value` de 5 à 30 °C, ou `{var:Nom}` |
| `auto` / `on` / `off` | mode Auto, Marche ou Arrêt (refusé si la zone est désactivée) |
| `frost` / `unfrost` | active ou quitte le hors-gel (chauffage seulement) |

- `zone` est l'identifiant stable de la zone (`uid` de `GET /api/thermostats`) ; s'il vaut 0, la zone est cherchée par son nom (`actionName`)
- **Pendant le hors-gel, une nouvelle consigne ne l'interrompt pas** : elle est gardée et s'applique à la sortie du hors-gel
- Une consigne hors limites, ou une variable qui n'est pas une température, est refusée : la consigne en cours ne change pas

```json
{ "type": "thermostat", "zone": 1, "actionName": "Salon", "op": "set", "value": "20" }
```

Disponible aussi dans les groupes d'actions.

---

## 7. Actions contraires (SINON)

Les actions SINON s'exécutent **une seule fois** lors de la transition de l'état VRAI → FAUX, c'est-à-dire quand les conditions qui étaient vraies redeviennent fausses. Elles supportent les mêmes types que les actions SI.

**Exemple :**
```
Condition : Température salon > 26 °C

Actions SI    → Activer ventilateur (ON)
Actions SINON → Désactiver ventilateur (OFF)
```

> **Important :** Les actions SINON ne se déclenchent que s'il y a eu au préalable une transition FAUX→VRAI (la règle a déjà déclenché ses actions SI).

---

## 8. Variables dans les notifications

Le titre et le message d'une notification (et l'URL et le corps d'une requête HTTP) peuvent contenir des variables remplacées dynamiquement :

| Variable | Contenu |
|---|---|
| `{rule}` | Nom de la règle |
| `{date}` | Date et heure de déclenchement formatée |
| `{time}` | Heure de déclenchement (HH:MM) |
| `{ts}` | Heure Unix en secondes |
| `{value}` | Valeur du 1er capteur (condition device) avec unité |
| `{device}` | Alias/modèle du 1er appareil |
| `{threshold}` | Seuil défini dans la 1ère condition device |
| `{value_N}` | Valeur du Nème capteur (N = 1, 2, 3…) |
| `{device_N}` | Alias/modèle du Nème appareil |
| `{var:Nom}` | Valeur de la variable virtuelle *Nom* (« Activé » / « Désactivé », nombre avec unité, choix, texte) |

**Exemple de titre :**
```
Alerte température — {device}
```

**Exemple de message :**
```
La {device} mesure {value} (seuil : {threshold}).
Relevé le {date}.
```

**Résultat rendu :**
```
Alerte température — Capteur Salon
La Capteur Salon mesure 27,5 °C (seuil : 25).
Relevé le 01/06/2025 14:32.
```

---

## 9. Exemples complets

### Exemple 1 — Volet automatique le matin en semaine

**Objectif :** Ouvrir le volet du salon à 7h30 du lundi au vendredi.

```
Nom        : Volet salon matin
Déclencheur: Timer

Conditions :
  Heure précise  ==  07:30
  ET Jour de semaine  in  Lundi, Mardi, Mercredi, Jeudi, Vendredi

Mode       : Une seule fois
Durée      : 0 min

Actions SI :
  Volet salon → Ouvrir
```

---

### Exemple 2 — Alerte température avec notification

**Objectif :** Être alerté si la cave dépasse 12 °C et activer un ventilateur.

```
Nom        : Température cave
Déclencheur: Timer

Conditions :
  Capteur cave — Température mesurée  >  12

Durée      : 5 min  (évite les pics transitoires)
Mode       : Une seule fois

Actions SI :
  Notification — "⚠️ Cave surchauffée" / "Température {value} (seuil 12°C) — {date}"
  Ventilateur cave → ON

Actions SINON :
  Ventilateur cave → OFF
```

---

### Exemple 3 — Présence nocturne

**Objectif :** Allumer une veilleuse la nuit si un mouvement est détecté.

```
Nom        : Veilleuse nuit
Déclencheur: Événement sur Capteur couloir — Occupancy (0x0406)

Conditions :
  Capteur couloir — Occupancy  ==  1
  ET Plage horaire  22:00 → 07:00  dans la plage

Mode       : Répété
Intervalle min : 1 min  (évite le clignotement)
Max/jour   : 0 (illimité)

Actions SI :
  Veilleuse couloir → ON

Actions SINON :
  Veilleuse couloir → OFF
```

---

### Exemple 4 — Comparaison de deux capteurs (double zone)

**Objectif :** Ouvrir une fenêtre de ventilation quand le salon est plus chaud que l'extérieur de 3 °C minimum.

```
Nom        : Ventilation naturelle
Déclencheur: Timer

Conditions :
  Capteur salon — Température  >  Capteur extérieur  (offset : +3)

Durée      : 10 min
Mode       : Une seule fois

Actions SI :
  Fenêtre salon → Ouvrir

Actions SINON :
  Fenêtre salon → Fermer
```

---

### Exemple 5 — Régulation solaire dynamique

**Objectif :** Moduler le niveau d'un chauffe-eau en fonction de la puissance solaire disponible.

```
Nom        : Chauffe-eau solaire
Déclencheur: Événement sur Compteur solaire — Puissance (0x0B04)

Conditions :
  Compteur solaire — Puissance active  >  500  (W)

Mode       : Répété
Intervalle min : 5 min

Actions SI (valeur dynamique) :
  Source : Compteur solaire → Puissance active
  Coeff = 0.02  |  Offset = 0
  Cible : Relais chauffe-eau → SetLevel
  → 500 W → 10 % | 2500 W → 50 % | 5000 W → 100 %

Actions SINON :
  Relais chauffe-eau → OFF
```

---

### Exemple 6 — Gel hivernal

**Objectif :** Activer le chauffage de la véranda si la température extérieure passe sous 2 °C pendant la nuit, mais seulement d'octobre à mars.

```
Nom        : Anti-gel véranda
Déclencheur: Timer

Conditions :
  Capteur extérieur — Température  <  2
  ET Plage horaire  20:00 → 08:00  dans la plage
  ET Mois  >=  10
  OU Mois  <=  3

Durée      : 2 min
Mode       : Une seule fois
Max/jour   : 5

Actions SI :
  Chauffage véranda → ON
  Notification — "Anti-gel activé" / "Temp. extérieure : {value}. Gel prévu."

Actions SINON :
  Chauffage véranda → OFF
```

---

### Exemple 7 — Limite de consommation quotidienne

**Objectif :** Couper la prise d'un appareil énergivore une fois 3 kWh consommés dans la journée.

```
Nom        : Budget énergie four
Déclencheur: Timer

Conditions :
  Prise four — Énergie cumulée  >=  3000  (Wh)

Mode       : Une seule fois
Max/jour   : 1

Actions SI :
  Prise four → OFF
  Notification — "Budget énergie atteint" / "La prise four a consommé {value} Wh aujourd'hui."
```

### Exemple 8 — Bouton sans fil qui ferme tous les volets

**Objectif :** un appui simple sur le bouton 2 d'un SONOFF SNZB-01M ferme tous les volets, grâce au groupe d'actions « Fermeture des volets ».

```
Nom         : Bouton fermeture volets
Déclencheur : Événement — Bouton → Action

Conditions :
  Bouton — Action  ==  single_button_2

Mode        : Répété à chaque évaluation

Actions SI :
  Groupe d'actions → Fermeture des volets
```

> **Pourquoi le mode Répété ?** En mode « Une seule fois », les actions ne partent que lors du passage FAUX → VRAI. Après un premier appui, l'action reste `single_button_2` : un second appui identique ne ferait pas changer l'état de la condition, et le groupe ne serait pas redéclenché. En mode Répété, avec un déclencheur Événement, chaque appui déclenche le groupe.

---

## 10. Cas avancés

### Chaînage de règles via attributs intermédiaires

Il n'existe pas de déclencheur direct "règle B se déclenche quand règle A est vraie". En revanche, vous pouvez utiliser un **groupe Zigbee** ou une **prise virtuelle** comme intermédiaire : la règle A active un attribut, la règle B surveille cet attribut.

### Migration automatique des anciennes plages horaires

Les règles créées avec l'ancienne interface utilisant des `timeRanges` sont **automatiquement converties** au chargement en conditions de type `time_range` + `weekday`. Aucune action manuelle n'est requise.

### Stockage en PSRAM

Toutes les règles, conditions et actions sont stockées en PSRAM (mémoire externe) pour préserver la RAM interne de l'ESP32-S3. La limite pratique dépend de la taille disponible en PSRAM (8 Mo sur la plupart des modules S3).

### Persistance de l'état

L'état de chaque règle (`0` = faux, `1` = vrai déclenché, `2` = en attente de durée) est persisté dans `/config/statusRules.json` sur LittleFS. Cela permet de :
- Retrouver l'état après un redémarrage
- Éviter de ré-exécuter les actions SI au boot si la condition était déjà vraie

### Format de la valeur dans les conditions `device`

La valeur de comparaison s'exprime **dans l'unité affichée à l'écran**, après application du coefficient du template. Inutile de saisir la valeur hexadécimale brute Zigbee.

```
Température : saisir 21.5 (et non 0865 hex)
Humidité    : saisir 65   (et non 1F40 hex)
Puissance   : saisir 1500 (et non 17D0 hex)
```

### Opérateurs textuels

Pour les attributs dont la valeur est une chaîne de caractères (ex : état d'une IAS Zone : `"open"`, `"close"`), les opérateurs `==` et `!=` effectuent une **comparaison insensible à la casse**.
