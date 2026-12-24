# Preloaded mods

Ship reviewed, default-disabled packages here:

```text
packages/<package-id>/<version>/
  manifest.toml
  …
```

Build wiring copies `mods/preloaded/packages` next to the game executable as
`mods/bundled/`. That tree is build output: every build wipes and re-stages it,
so nothing you place there by hand survives.

Player-installed `.psxmod` archives live in `mods/installed/`, which the
launcher owns and no build ever touches. Install them through the launcher Mods
manager rather than committing them here.

See `psxrecomp/docs/MOD_PACKAGES.md`.

The manifests of the enhancements shared with the other Syphon Filter ports (character geometry, widescreen,
near clip, mouse aim, right-stick camera, distant characters) are generated: edit `sf_engine_manifests.toml` (this
game's values) or the templates in `port-common/sf-engine/manifests/`, then run
`python3 port-common/tools/sf_manifests.py --port .` and commit the result (`--check` fails when one has drifted).
