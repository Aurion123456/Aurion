# AurionUI — UI complète Aurion (dihh-master) pour ce Module

## Organisation (ce dossier)

- `AurionUI/` — UI complète injectée (`AurionUI.exe`), copie adaptée ci-dessous
- `AurionLoader/` — loader autonome Aurion (`AurionLoader.exe`), même base
- `Launcher/` — `AurionLauncher.exe` (réutilise `AurionLoader/src/install_layout.*`)
- `build.bat` — build AurionUI → `build\bin\x64\Release\` (dossier partagé, racine du dépôt)

Hors de ce dossier : le Module (`Aurion.vcxproj`, racine), le décompileur
(`decompiler/`), les dépendances vendored (`not/third_party/`).

`AurionUI.exe` est désormais l'UI complète du loader Aurion
(dihh-master/Loader, copiée dans `injector/AurionUI/`) : shell Direct2D
monochrome, rail d'activité, sidebar explorer, onglets éditeur avec
coloration, console TERMINALS, pages Home/Hub/Accounts/Versions/Settings,
injecteur intégré (LoadLibraryW + manual-map fallback, appel
`emu_attach` distant), exécution par instance (protocole PDX1) avec
repli legacy TCP 127.0.0.1:6969, payloads locaux `Module.dll` /
`decompiler.exe` à côté de l'exe (aucun téléchargement si présents).

Build (sorties toujours dans le dossier partagé) :

```powershell
.\injector\build.bat          # AurionUI.exe -> build\bin\x64\Release\
msbuild decompiler\Decompiler.vcxproj /p:Configuration=Release /p:Platform=x64  # via decompiler\build.bat
msbuild Aurion.sln /p:Configuration=Release /p:Platform=x64            # Module.dll + AurionUI/AurionLoader/AurionLauncher/decompiler
```

Projet : `injector/AurionUI/AurionUI.vcxproj` (toolset v143, rejeu v145 auto
dans build.bat si seul VS 2026 est installé).

## Adaptations pour cohabiter avec CE Module.dll (Orion)

Le module de ce dépôt enregistre ses instances et son token sous
`%LOCALAPPDATA%\Orion\` et exporte `orion_emu_attach`, là où l'UI
Aurion attend `%LOCALAPPDATA%\Aurion\` et `Aurion_emu_attach`.
Correctifs minimaux dans la copie `injector/AurionUI/` :

- `src/injector.cpp` : résolution d'export avec repli
  `orion_emu_attach` si `Aurion_emu_attach` est absent ; création de
  `%LOCALAPPDATA%\Orion\external-<pid>.flag` avant chargement (mode
  UI externe de notre module, sans effet sur le module Aurion).
- `src/aurion/payload.cpp` : le payload local `Module.dll` est accepté
  s'il exporte `Aurion_emu_attach` **ou** `orion_emu_attach`
  (notre DLL à côté de l'exe est donc utilisée telle quelle).
- `src/instance_client.cpp` : `EnumerateInstances()` scanne les deux
  registres (`Aurion\instances` + `Orion\instances`, dédupliqué par
  pid) ; `SendLegacyScript()` retombe sur `Orion\port.token` si
  `Aurion\port.token` est absent.

Le contrat interne du module (chemins `%LOCALAPPDATA%\Orion\`, token,
registres) reste inchangé : c'est ce que `Module.dll` lit/écrit.

## Logo

Le logo santa-A fourni est en ressource : `assets/aurion.ico`
(icône fenêtre, id 1) et `assets/aurion-logo-white.png` (id 201,
dessiné par l'UI).

## Vérification faite

- Build complet sans erreur (22 fichiers TU de l'UI), exe lancé :
  shell Aurion V1 affichée, « Local Module.dll beside loader will be
  used; skipping CDN fetch » + idem decompiler dans les TERMINALS.
- `python not/ci_smoke.py` : 43/43.
- Non testé en live de bout en bout : Inject + Run sur un Roblox
  vierge via cette UI (aucun client ne tournait à la fin du test).
