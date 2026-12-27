# memory.md — notes du bench (spirit)

## Incident 2026-12-27 — émulateur cassé par la passe stealth

- Commit `cc1e8a2` (passe anti-détection) touchait aussi l'émulateur : `emu.ini` → `runtime.ini`, `RT_*` env/config, logs neutres, hooks registre retirés, pool de trampolines passé d'une section PE statique à `VirtualAlloc` RW→RX, `Aurion_emu_attach` → `ModAttach`.
- Résultat : Roblox ne lançait plus via l'émulateur.
- Revert `14d8c0f` : `emulator/` restauré à `4679a8b` (sources, tools, `emu.ini`, `runtime.ini` supprimé), seule ligne gardée : `ATTACH_EXPORT = "ModAttach"` dans `emulator/src/emu_api.hpp` pour rester compatible avec l'export de `Module.dll`.
- Après revert : lancement OK, tests émulateur 17/17.
- Cause probable du break : pool tramp `VirtualAlloc` hors plage rel32 des hooks d'import + défauts `runtime.ini` + hooks registre retirés.

## Règles apprises

- **Émulateur gelé** : aucune modification de `emulator/` dans une passe stealth sauf demande explicite de Sam. Si rebuild nécessaire : restaurer temporairement `emulator/Makefile` et `emulator/assets/payload.zst` depuis `93ca50b`, `nmake all test` sous `vcvars64.bat`, puis supprimer.
- Une passe stealth = **Module + loaders** (+ `not/` scripts). L'émulateur n'est pas un asset de release.
- **Jamais** remplacer une section PE/tramp statique par un `VirtualAlloc` arbitraire sans vérifier la portée des sauts rel32.
- **Tester le lancement réel** avant de dire que c'est cuit ; un build qui passe les tests unitaires ne prouve pas que le client démarre.
- **Périmètre serré, diff relu, preuve avant ship** : ne pas toucher ce qui marche "au cas où".
- **Revert ciblé** : restaurer le dossier concerné, garder uniquement l'écart de compatibilité nécessaire, rebuild + test, commit + push.

## État courant

- HEAD `main` = `a4d97c8` (fix moniteur émulateur), précédé de `12edb4a` (revert b6f60c1), `b6f60c1`, `7c7ab76`, `41795b1` (mono-instance), `14d8c0f`. Remote `main` aligné.
- Release `v1.1.6` (assets vérifiés, republication mono-instance) :
  - `Module.dll` 25 385 984 B — `acda94a0afe73dec7c8798d66300130a21f95241628816af310297555d1058fd`
  - `AurionLoader.exe` 2 991 616 B — `7a7b30b78fab94bca0e6db473c7a0fd5c80e7b34545f1c352b430219de337eb5`
  - `AurionUI.exe` 3 086 336 B — `fde63ba31e697b0cac617e4f8f3bfccd6017d5b68bafd55e633ff99527b7c493`
  - `decompiler.exe` 16 314 368 B — `61bbddde018b761d6b7d8affa15d709aa4b7ae84cb220f4dc6b207b6fc3e5780`
  - `SHA256SUMS.txt` 320 B — `39ea9945d88e92076509dca916c5e09f5388cdd25e52d1f5b03460def78bc52f`
- Pins loaders (`payload.cpp`, les deux trees) : Module `acda94a0…` / 25 385 984 B ; decompiler `61bbddde…`.
- Noms conservés volontairement : `AurionLoader.exe`, `AurionUI.exe`, `AurionLauncher.exe`, URLs `Aurion123456/Aurion`, `AURION_VERSION`, secrets CI `AURION_SIGNING_KEY`/`AURION_REQUIRE_SIGNING`, `.vcxproj`.
- Module : export `ModAttach` seul ; watermark/blobs XOR (`BuildMark`, `BrandTag 0x6D2F91C4u`), plus de section `.aurion` ; zéro string `Aurion`/`.aurion`/`Emu4080`/`C:\Users`.
- Loaders : chemins `%LOCALAPPDATA%\Runtime` / `%APPDATA%\Runtime`, staging `RuntimeLoader-*`, env `RT_*`, `ModAttach` seul, pas de PDB en Release.
- `tovek_ffi.lib` reconstruit (`tk_decompile`/`tk_free`, `--remap-path-prefix`).

## Commandes utiles

- Watermark : `python not\gen_build_watermark.py`
- Module : `MSBuild.exe Aurion.vcxproj /p:Configuration=Release /p:Platform=x64 /p:PlatformToolset=v145 /m /nologo /v:minimal`
- Loaders : MSBuild `injector\AurionLoader\AurionLoader.vcxproj`, `injector\AurionUI\AurionUI.vcxproj`, `injector\Launcher\AurionLauncher.vcxproj` (même props)
- Smoke : `python not\ci_smoke.py` (attendu 43/43)
- Émulateur : restaurer `Makefile` + `assets/payload.zst` depuis `93ca50b`, puis `cmd /c '"...\vcvars64.bat" >nul && nmake /nologo all test'` dans `emulator/`, nettoyer après.
- Les deux trees `injector/AurionLoader/src` et `injector/AurionUI/src` sont identiques : toujours appliquer le même changement aux deux.


## Passe mono-instance (41795b1)

- Commit `41795b1` : suppression du dispatch multi-instances, de la selection de cibles, de l'onglet Instances du Module, du menu instance loader et des outils MCP `list_instances` / `execute_on_instances` / `get_dispatch_status`.
- Module : `Instances` mono (self unique, `%LOCALAPPDATA%\Runtime\instances\instance.json`, serveur PDX1, ping, execution locale via `task_scheduler::RequestExecution`).
- Loaders (2 trees identiques) : `EnumerateInstances` lit uniquement `instance.json` ; cible unique `instances.front()` ; fallback legacy 7799 conserve ; UI mono (statut, sidebar, chip, home, plus de menu de cibles).
- Release v1.1.6 republiee et verifiee : Module `acda94a0afe73dec7c8798d66300130a21f95241628816af310297555d1058fd` 25 385 984 B ; Loader `7a7b30b78fab94bca0e6db473c7a0fd5c80e7b34545f1c352b430219de337eb5` 2 991 616 B ; UI `fde63ba31e697b0cac617e4f8f3bfccd6017d5b68bafd55e633ff99527b7c493` 3 086 336 B ; decompiler inchange `61bbddde018b761d6b7d8affa15d709aa4b7ae84cb220f4dc6b207b6fc3e5780` ; SHA256SUMS `39ea9945d88e92076509dca916c5e09f5388cdd25e52d1f5b03460def78bc52f` 320 B.
- Smoke 43/43 ; pins `payload.cpp` alignes Module `acda94a0...` ; emulateur intact.

## Correctif moniteur émulateur (a4d97c8)

- Symptôme console : `LUAU GUARDS [WAITING]`, `SESSION / HEARTBEAT [N/A]`, `ring head=0/65536`, `log 0xFFFFFFFFFFFFFFFF 0B`.
- Causes : `violation::spawn()` retournait immédiatement si `stealth` → thread fixer jamais lancé (ScriptContext/Lua slots/Heartbeat jamais rafraîchis) ; `detlog::det_init()` exigeait `!stealth` → sink mémoire/ring non initialisé ; handle de log invalide affiché brut.
- Fix :
  - `emulator/src/violation.cpp` : suppression du garde `config::stealth()` dans `spawn()` (garde `violation_enable()` + once-guard conservés).
  - `emulator/src/detlog.cpp` : `ensure_memory_sink()` initialise le ring mémoire dès que `debug_log`/`observe()`/`debug_console()` ou l'ouverture runtime de la console (`emu.console`) est actif, même en stealth ; les écritures disque (`detlog.jsonl`, `boot.log`) restent supprimées en stealth. `open_console()` appelle `ensure_memory_sink()`.
  - Console : `log off fail=0` quand le handle est invalide au lieu de `0xFFFFFFFFFFFFFFFF 0B`.
  - Surfaces diagnostiques restaurées : `debug_log`, `status_file`, `mux_write`, `win_crash_dialog` (défauts `false` dans `emu.ini` / `config.hpp`).
- Build : `nmake /nologo all test` → `C++ tests: 17 passed, 0 failed` ; `RobloxPlayerBeta.dll` 38 043 136 B — `ECF86AED6F6927308D5D1F8F64642A2836421C4BE46A959B608F4320CA4469DA`.
- `emulator/Makefile` et `emulator/assets/payload.zst` restaurés temporairement depuis `93ca50b` puis supprimés. Les tests `emulator_tests.exe` lisent `assets/payload.zst` : les relancer sans l'asset donne 2 faux échecs (15/17) ; restaurer l'asset le temps du run.


## UI Runtime Loader (WIP non commit)

- Theme Runtime par defaut : graphite neutre (bg 0x111112, elevation 0x171718, panneau 0x0E0E0F) + accent rouge 0xE5484D, semantiques Success/Warning/Danger/Info dediees, Col::Code[0..3] = {0xE5A3A3, 0xD4B07A, 0x97BE9E, 0x6C6C75}.
- Home v6 : header nu Runtime + v1.1.6, filet, deux colonnes Actions / Recent (lignes 30 px, hover fond + filet rouge 2 px, New script en texte rouge), ligne de statut en pied, une colonne sous 480 px. Plus de cadres ni panneaux.
- Shell : fond plat (`RenderBackground` retourne immediatement apres `FillRect(Col::Bg)` : plus de radial glow, watermark, vignette, noise, edge glow ni gradient). Metriques compactes (TitleH 30, ActivityW 38, SidebarW 176, TabH 32, CrumbH 22, StatusH 20, ActivityItemH 32). Run = bouton rectangulaire bordé comme Inject/Layout, icone rouge. Fermeture fenetre 0xE81123, logs colores, modales/boutons primaires accent, popup Discord compacte 400x178.
- Settings compacte : sidebar 200 px, titre 15 px, recherche 28 px, categories 28 px (pitch 30), lignes de reglages 60 px, header de page 16 px, zone contenu a sideR+28. Appearance : onglets 96 px (Themes/Background/Effects/Music sans troncature), cartes preview rectangulaires plates (Col::BgElev, sans glow ni pill), boutons New theme/Paste/Import en Chip rectangulaire, groupes en casse normale.
- Libelles de section normalises (plus de TextSpaced/majuscules : Scripts, Roblox, Instances, Terminals, Sources, Filters, Sort, Featured, All scripts, Actions, Launchers, Installed versions, Runtime supports/Roblox live/Your setup) dans ui_shell.cpp et ui_pages.cpp.
- gfx.cpp : FillRound/StrokeRound dessinent des rectangles (rayon ignore) -> coins droits partout.
- Arbres AurionUI/src et AurionLoader/src synchronises (diff 0, 40 fichiers) ; AurionUI.exe reconstruit (x64 Release v145) ; captures verifiees (home, editor, popup, hub, appearance) ; smoke 43/43. Non commite, payload.cpp non re-pinne, release non republiee.
- Emulateur : moniteur console (detlog.cpp/hpp, probes.cpp, emu.ini) non commite ; RobloxPlayerBeta.dll 38 042 624 B SHA-256 09CD8B6FC9533546699D7ED786542C0F0E6EE5CA6E9B2284EDF20F3BE11EE376.


## Passe UI : agrandissement + polices + coins carres (2026-12-27, non commit)

- Echelle globale : `Metrics::UiScale` 1.0 -> 1.2 (dessin D2D transforme + souris /1.2) ; fenetre par defaut 1003x558 (visible 989x544, format large demande par Sam) ; mins 590x398 ; `config.*` defauts 1003x558, `kMinWidth/Height` 590/398.
- Polices emballees : Inter Hinted (Regular/Medium/SemiBold/Bold) pour l'UI, JetBrains Mono (Regular/SemiBold) pour l'editeur/terminal/labels mono. Remplace IBM Plex dans `assets/fonts` + `aurion.rc` (202-207), OFL conservees. `Metrics::UiFont/MonoFont`, `fonts[]` editeur, liste Settings et `editorFont` mis a jour ; defaut `editorFontSize` 12 (physique ~14.4 px).
- `applyWindowChrome` : `DWMWCP_DONOTROUND` (plus de coins arrondis DWM) ; `Gfx::ApplyCornerMask` neutralise (plus de masque arrondi 16 px sur la surface layered) ; bordure fenetre `DrawSquareShellBorder` en gris clair `#C1C0BB` 1 px (couleur swatch Sam).
- Fix derive de taille fenetre : DWM rogne le thick frame apres ShowWindow (-14 px) -> `windowPadW/H` captures apres `UpdateWindow` et rajoutes a la sauvegarde dans `LoaderShutdown` ; `loader.ini` reste a 735x558 et la fenetre visible a 721x544 a chaque lancement.
- Arbres `injector/AurionUI` et `injector/AurionLoader` synchronises (src, assets/fonts, aurion.rc identiques). `AurionUI.exe` reconstruit (x64 Release v145). `python not\ci_smoke.py` 43/43. `loader.ini` local : window_w=735, window_h=558, editorFontSize=12. Non commite, pins/release inchanges.


## Passe theme gris #808080 (2026-12-27, non commit)

- Theme Runtime passe clair gris `#808080` : `bg1=0x808080`, `bg2=0x868686` (editeur), `panel=0x787878`, `light=true`, `accent=0x1E1E1E`, code `{ 0x1F4E9C, 0x8A4A12, 0x1E6A34, 0x4E4E4E }` dans `themes` (`app.cpp`) ; `Col::SynText` special Runtime conditionne `!th.light`.
- `ui_shell.cpp` + `ui_home.cpp` : tous les `RawHex` gris neutres passent par `Hex()` (remappes par le theme via `LegacyRemap`/`RemapNeutral`) ; restent en `RawHex` : overlay noir, tuile Discord + logo blanc, bordure `#C1C0BB`. Logs : `Col::Success/Warning/Danger/Text2`.
- Verifie en capture : UI entiere gris #808080, texte sombre, editeur plus clair, bordure claire, popup et boutons lisibles.
- REVERT (meme jour) : Sam a rejete le theme clair (? c blanc sa ?) -> retour au theme sombre Runtime d'origine (`{ 0x151515, 0x161616, 0x151515, 0x8A8A8A, { 0x82AAFF, 0xD19A66, 0xA7C080, 0x5C6370 }, 0xD8D8D8, false, false, 0 }`). Bordure shell passee a `#808080` 2 px (`DrawSquareShellBorder`). `loader.ini` local : window 1003x558, theme=Runtime, editorFontSize=12.

## Passe polices Geist + rendu plat (2026-12-27, non commit)

- Polices : Inter + JetBrains Mono remplacees par Geist (Regular/Medium/SemiBold/Bold) et Geist Mono (Regular/SemiBold), OFL v1.10.0 (vercel/geist-font) dans `assets/fonts` des 2 arbres + `aurion.rc` 202-207, `Metrics::UiFont = "Geist"`, `Metrics::MonoFont = "Geist Mono"`, `editorFont` et listes Settings/editeur mis a jour.
- Passe 1 ? textures ? (grain `Gfx::Noise`, halos `RadialGlow`, vignette, sheens, gradient partout, ombres multi-couches) jugee ? trop ai slop ? par Sam -> entierement retiree : `Gfx::Noise` supprime (gfx.h/cpp), `SoftShadow`/`TopSheen` supprimes, `RenderBackground` reste un aplat `Col::Bg`.
- Rendu final volontairement plat et net (style Void/Potassium) : surfaces uniformes + hairlines 1 px, aucun grain/glow/degrade. Titre, onglets, toolbar, panneau droit, Output, editeur (gouttiere 1 cran plus sombre + separateur, ligne active = aplat `Alpha(Text, 0.045)` + tick accent 2 px, caret accent, scrollbar plate) ; bouton primaire Execute = aplat `Col::Accent` + texte `AccentFg` ; popups/dialogues = `DrawSheet` (deux offsets d'ombre courts 0.34/0.16, aplat `GlassPopup`, bordure `GlassLine`), tuile Discord plate `0x5865F2`.
- Captures PrintWindow verifiees (main, popup, Settings, Hub, Versions) ; arbres src + assets + rc synchronises ; `AurionUI.exe` reconstruit (x64 Release v145) ; `python not\ci_smoke.py` 43/43. Non commite, pins/release inchanges.


## Passe revert UI upstream (2026-12-27, non commit)

- Sam a demande de reprendre l'UI de `C:\Users\Admin\Downloads\Aurion-main` (verifie : identique a `HEAD` de notre repo pour tout `injector/AurionUI` et `injector/AurionLoader`).
- `injector/AurionUI` + `injector/AurionLoader` remplaces par copie miroir d'Aurion-main : polices IBM Plex restaurees, Geist supprime, rc/vcxproj/assets d'origine. Tout le travail UI local (UiScale 1.2, 1003x558, coins carres, theme sombre modifie, bordure #808080, Geist, refonte plate) est annule cote injector.
- `AurionUI.exe` reconstruit (x64 Release v145) et capture PrintWindow verifiee : UI upstream (sidebar, Home, onglets, terminal, popup Join the Discord). Fichiers emulator/* preserves. Pins/release inchanges, tout non commite.
