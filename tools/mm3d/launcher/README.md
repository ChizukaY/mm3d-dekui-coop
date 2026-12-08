# DekuiLauncher

Petit lanceur Windows (aucun runtime à installer : .NET Framework 4, présent dans Windows 10/11)
qui garde un dossier Dekui à jour à partir des releases GitHub du mod co-op, puis lance `Dekui.exe`.

- Il se place à côté de `Dekui.exe` (il est déjà dans le zip de chaque release).
- Au démarrage il lit `https://api.github.com/repos/ChizukaY/mm3d-dekui-coop/releases/latest`.
  Si le tag diffère de `release-tag.txt`, il propose la mise à jour et affiche le changelog.
- Mise à jour : zip téléchargé dans `%TEMP%`, taille vérifiée, SHA-256 vérifié (asset `.sha256`),
  décompressé dans `launcher\staging`, puis chaque fichier du programme est remplacé.
  `user\` (sauvegardes, réglages, `coop.ini`) et les fichiers ajoutés par le joueur ne sont jamais touchés.
  Les fichiers remplacés vont dans `launcher\backup` : bouton « Revenir à … ».
- Hors ligne ou erreur GitHub : il lance simplement la version installée.
- `Dekui.exe` est lancé avec `SDL_JOYSTICK_HIDAPI=0`.
- Sans jeu à côté de `Dekui.exe` (ou si la ROM a disparu), il demande la ROM du joueur (« Choisir la ROM... »),
  la vérifie comme Dekui (cartouche NCSD, Majora's Mask 3D USA, décryptée, Rev 1 par SHA-256) et la copie à côté.
  Aucune ROM n'est fournie ni téléchargée.

`launcher.ini` (facultatif, à côté) :

```
repo=ChizukaY/mm3d-dekui-coop
asset=Dekui-*-Windows-x64.zip
skip=v0.2.0
```

Ligne de commande (tests) : `--update` (installe sans fenêtre), `--rollback`, `--no-launch`, `--rom <fichier>`.
Journal : `launcher\launcher.log`.

Build : `powershell -ExecutionPolicy Bypass -File tools/mm3d/launcher/build_launcher.ps1`.
Release : pousser un tag `v*` ; `.github/workflows/release.yml` construit et publie
`Dekui-coop-<tag>-Windows-x64.zip`, son `.sha256` et `DekuiLauncher.exe`
(`tools/mm3d/windows/release-assets.sh`).
