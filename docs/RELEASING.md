# Releasing

The steps are the same in every port and are in the shared guide, `port-common/docs/RELEASING.md`
([on GitHub](https://github.com/thypirate/psx-port-common/blob/main/docs/RELEASING.md)).
Read it first. This file has only what is different here.

The guide's sections: "Versions", "Test build after every push", "1. Prepare", "2. Playtest" (the zip, the kit, the
setup launcher), "3. Publish", "Releasing fixes without what came after them (release branch)".

## This port's values

The names the guide writes as `<PRODUCT>`, `<ENV_PREFIX>` and so on are in `packaging/port.env`.

| | |
|---|---|
| Disc | one: Syphon Filter 3 (USA), SCUS-94640 |
| Setup launcher | `SyphonFilter3.exe`, built with `-DSF3_SETUP_HOST=ON` |
| Game | `SyphonFilter3_Recompiled.exe` |
| Developer build folder | `build-win-pgxp` (`CLAUDE.md`, "Windows build") |
| Disc image the exe audit reads | `disc/Syphon Filter 3 (USA).bin`, or `SF3_DISC_BIN` |
| Debug port of the test build | 4399 |
| Skip one test build | `SF3_NO_TEST_BUILD=1 git push` |

## Kit test

`generate`'s overlay pass needs the retail BIOS when `aot/overlays.json` sets `bios_resident`. v0.9.0's Windows kit
failed on a player's machine without a BIOS, and nothing before publishing caught it: the test build sets
`PSXRECOMP_BIOS_ROM`. So build the kit three times, each in a fresh folder:

1. `SyphonFilter3.exe`, with the CUE picked in its wizard;
2. `Build_From_Disc.cmd` with only the CUE;
3. `Build_From_Disc.cmd` with the CUE and the BIOS.

Each must build and reach gameplay.

## Notes

- The first test build takes about 15 minutes (generate, a full compile with ccache, the BIOS backend). Later ones only
  rebuild what changed.
- v0.4.8 shipped an exe that linked a recompiled retail BIOS. `package_windows.sh` refuses that since then.
- Releases up to v0.4.10 also carried the Windows zip. v0.4.10 was made from a release branch.
- The tag `v0.1.0` has no release: it only marks where the versions start.
