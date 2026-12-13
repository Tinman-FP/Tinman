# PrusaSlicer 3 YAML presets to Tinman presets

`prusa_yaml_to_tinman.py` reads the vendor presets that PrusaSlicer 3.0 keeps as YAML and writes
Tinman machine, process and filament presets for the printer configurations you choose, such as
the CORE One INDX tool changers. It uses only the Python 3 standard library.

```
python3 scripts/prusa_yaml/prusa_yaml_to_tinman.py list --bundle <PrusaResearch folder>
python3 scripts/prusa_yaml/prusa_yaml_to_tinman.py generate --bundle <PrusaResearch folder> \
    --printer-config c1indx-4t c1indx-8t --out <folder>
python3 scripts/prusa_yaml/prusa_yaml_to_tinman.py compare --generated <folder> \
    --machine "Prusa CORE One INDX 8T HF 0.4 nozzle"
```

- **The bundle** is `resources/presets/prusa-research-fff/PrusaResearch/` in a PrusaSlicer 3.0
  source tree (tag `version_3.0.0-alpha15` was used), or the same folder inside the PrusaSlicer 3.0
  app. `PRUSASLICER_PRESETS` can name it instead of `--bundle`.
- **`list`** prints the printer configurations in `vendor.yaml`.
- **`generate`** writes `machine/`, `process/` and `filament/` JSON plus `report.json`. Each
  printer configuration gives one machine preset, a process for each print preset, and every
  filament the configuration is compatible with. The presets are standalone user presets
  (`inherits` is empty), named with `--suffix` (default ` - PrusaSlicer 3`), and can be imported
  with File > Import > Import Configs. A key the YAML does not set takes Tinman's default.
- **`compare`** prints a Markdown table of the values that differ from a bundled machine preset
  and the processes and filaments compatible with it, paired by the name before ` @`.

## How it works

- **Evaluation.** `prusa_presets.py` ports PrusaSlicer 3's preset evaluator: `inherits`,
  `unconditional_inherits`, nested `variants`, `condition` expressions over the printer, tool,
  sheet and feeder features, `match_mode`, derived names, and nil values (a nil filament value
  does not override the print). A tool-print preset's values override its print preset's.
- **YAML.** `mini_yaml.py` reads the subset of YAML that the vendor files use. Anything outside it
  stops with the file and line, so a change in Prusa's files can't be misread silently. On
  alpha15's bundle it gives the same result as PyYAML for all 327 files.
- **Keys.** The Tinman key list, option types, enum values and defaults are read from
  `src/libslic3r/PrintConfig.cpp` and `Preset.cpp` at run time, so a key Tinman gains later maps
  with no change here. A PrusaSlicer key maps to the Tinman key of the same name unless `RENAMED`
  renames it. Per-tool print settings such as retraction go to the machine preset, and a
  filament's to Tinman's `filament_*` override. The print and support entries in `RENAMED` agree
  with `PRUSA3_RENAMED_KEYS`, the PrusaSlicer 3 project import table in
  `src/libslic3r/Format/3mf.cpp` (PR #111); the tests check this when that table is present.
- **Values.** Enum names are translated (`VALUES`). Widths and speeds that PrusaSlicer gives as
  percentages are made absolute where Tinman needs millimetres or mm/s. A percentage extrusion
  width is of the nozzle diameter in PrusaSlicer 3.0 and of the layer height before it, so the
  PrusaSlicer version decides: `--prusaslicer-version`, else the `min_slic3r_version` that the
  vendor index beside the bundle (`PrusaResearch.idx`) gives the bundle's version, else 3.0.
  `report.json` names the version and the basis used. Shrinkage becomes
  Tinman's percentage of the final size. Pressure advance is sent as `M572` in the filament
  start G-code, as the bundled INDX profile does, because Tinman's `marlin2` flavour would send
  `M900`.
- **G-code.** Placeholders inside `{...}` and `[...]` are renamed to Tinman's. Tool features
  such as `nozzle_high_flow` become literals. `filament_abrasive`, `filament_flush_speed` and
  `filament_flush_volume` become Tinman expressions. A per-tool value that is a single value in
  Tinman loses its index. `is_nil()` of a filament override reads Tinman's `filament_*` key;
  `is_nil()` of a key Tinman never leaves nil becomes `== 0`. `report.json` lists every such
  replacement and any placeholder Tinman does not know.
- **Unmapped keys.** `report.json` lists every PrusaSlicer key with no Tinman equivalent, and
  why. For the CORE One INDX that is 9 printer, 19 print and 13 filament keys, such as
  `max_print_speed`, the `overhang_fan_speed_*` steps and `filament_spool_weight`.

## Limits

- The CORE One L INDX (`c1lindx-4t`, `c1lindx-8t`) is commented out in alpha15's `vendor.yaml`,
  so `generate` stops with "no printer_config 'c1lindx-4t'". Run it again when Prusa enables it.
- The generated G-code is PrusaSlicer 3's, renamed. Review it before shipping it in a bundled
  profile: alpha15's INDX start G-code checks for an older firmware than the bundled one.
- Tinman-only settings, such as the temperatures for other plate types, take Tinman's defaults.
  The default plate type follows the printer configuration's sheet (satin is Textured PEI).

## Tests

`scripts/tests/test_prusa_yaml_to_tinman.py` runs the generator on a small made-up vendor in
`scripts/tests/data/prusa_yaml/TestVendor` and checks the result against
`scripts/tests/data/prusa_yaml/expected`:

```
python3 -m unittest discover -s scripts/tests -t scripts -p "test_prusa_yaml*"
```

PrusaSlicer and its vendor presets are licensed under the AGPLv3, like Tinman. Presets generated
from them carry PrusaSlicer's values, so credit Prusa Research when you ship them.
