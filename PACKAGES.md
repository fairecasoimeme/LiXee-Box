# Paquets (niveau 2 des modules)

Page **Config > Modules**, section **Paquets**. Un paquet est un fichier JSON, sans code, qui étend la box sans recompiler le firmware. Le format est décrit dans le dépôt du catalogue (`LiXee-Box-packages`, README).

## 1. Ce qu'un paquet apporte

- **Modèles d'appareils IP** : même format que `tp/ip.json`. Ils sont lus par `ip_devices` depuis `/littlefs/pkg/<id>.models.json`, et la fiche de l'appareil prend son template dans ce fichier (`device_data_load_template` accepte un chemin absolu).
- **Services Internet** : un modèle avec `http.base` (`https://hôte`). L'URL relevée est `base + chemin`, avec les certificats du bundle (comme la mise à jour). L'appareil virtuel est créé à l'installation (`devices`), avec une clé dérivée de `<id>:<modèle>`. Ses valeurs suivent le chemin des appareils IP : fiche, règles, historique, MQTT, Matter, assistants IA.
- **Réglages** : saisis à l'installation, utilisés dans les URL (`{clé}`, encodés). `{date}` et `{date+1}` sont fournis par la box. Les secrets (`type: secret`) sont rangés sous `pass_<clé>`, jamais renvoyés par l'API.
- **Pilote intégré** : `requires.driver` (`freebox` aujourd'hui). Installer le paquet allume le pilote, le désinstaller l'éteint.

## 2. Origine et confiance

| Origine | Vérification |
|---|---|
| Catalogue LiXee | `index.json` signé (ECDSA P-256, SHA-256), clé publique dans `packages.cpp` ; SHA-256 de chaque paquet dans l'index |
| Livré avec le firmware | intégré au binaire (`components/packages/stock/`, `EMBED_TXTFILES`) |
| Fichier | non vérifié : affiché comme tel, permissions montrées avant l'installation |

- Catalogue par défaut : `https://raw.githubusercontent.com/fairecasoimeme/LiXee-Box-packages/main/`. Un autre catalogue (essais) se règle par `POST /api/packages {"action":"refresh","url":...}` (`"default"` pour revenir). Sa signature est vérifiée de la même façon.
- Un service ne joint que les hôtes de `permissions.internet`, en HTTPS. Un modèle du réseau local exige `permissions.lan`.
- Un paquet ne peut pas remplacer un modèle livré, personnel ou d'un autre paquet.
- La clé privée de signature n'est dans aucun dépôt.

## 3. Fichiers

- `/littlefs/pkg/<id>.json` : paquet installé.
- `/littlefs/pkg/<id>.models.json` : ses modèles.
- `/littlefs/pkg/<id>.state.json` : origine, vérification, réglages.
- `/littlefs/pkg/index.json`, `index.sig` : index du catalogue en cache, vérifié de nouveau au démarrage.
- `/littlefs/config/packages.json` : catalogue d'essai.

`pkg/` est sauvegardé et restauré avec les autres dossiers.

## 4. API

`GET /api/packages` renvoie la liste fusionnée : paquets installés, catalogue et paquets livrés. Elle donne la version disponible, la mise à jour proposée, les réglages (secrets signalés par `true`), les permissions et le nombre d'appareils.

`POST /api/packages` :

| `action` | Effet |
|---|---|
| `install` `{id, settings}` | catalogue (tâche de fond, `busy`) ou paquet livré, selon la version la plus récente ; sert aussi de mise à jour |
| `file` `{package, settings}` | paquet fourni, non vérifié |
| `settings` `{id, settings}` | réglages, relevé immédiat des services |
| `uninstall` `{id}` | retire ses appareils (fiches comprises), ses fichiers, éteint son pilote |
| `refresh` `[url]` | relit l'index (tâche de fond) |

## 5. Freebox

La Freebox n'est plus un module de Config > Modules mais un paquet livré (`freebox`, sans réglage). Ses modèles ont quitté `tp/ip.json`. Au démarrage, une box qui utilisait la Freebox reçoit le paquet sans rien perdre : soit l'accès était accordé (`freebox.json`), soit des appareils `Freebox` ou `Freebox-Presence` existaient.

## 6. Tests (Pro, 28/11/2026)

- Catalogue d'essai servi par le PC, signé avec la vraie clé : index vérifié, Météo téléchargée et installée. Valeurs conformes à Open-Meteo (Lyon puis Paris, puis Toulouse depuis la page), endpoint Matter créé. Persistance après redémarrage vérifiée.
- Refus vérifiés :
  - index modifié (signature invalide) ;
  - paquet modifié (empreinte différente) ;
  - hôte absent de `permissions.internet` ;
  - modèle déjà présent ;
  - réglage obligatoire manquant.
- Paquet fichier avec secret : le secret n'est jamais renvoyé, l'appareil le reçoit dans l'URL.
- Freebox : installation et désinstallation (menu affiché, puis masqué) ; migration simulée par un ancien `freebox.json` (accès accordé, sans `enabled`) : paquet installé au démarrage.

## 7. À faire

- Exemples de règles fournis par un paquet (`rules`, avec l'IEEE du service créé).
- Authentification OAuth2 « identifiants client » (RTE : Tempo, EcoWatt).
- Outils MCP : lister, installer, écrire un paquet personnel.
