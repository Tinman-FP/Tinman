# Tinman Privacy Policy

Last updated: 7 December 2026

This policy covers the Tinman desktop slicer on Windows (including the
Microsoft Store version), macOS and Linux. It describes what the app does on
the network and what it keeps on your computer, based on Tinman's source code
in this repository.

## In short

- The Tinman project runs no servers and has no accounts, analytics or crash
  reporting of its own. The app sends nothing to the Tinman project.
- Tinman talks to your printers when you set them up and use them.
- Unless you turn on stealth mode, Tinman also checks GitHub for a newer
  Tinman release, and checks for profile updates on servers run by the
  OrcaSlicer project and Bambu Lab (details below).
- Cloud services (Orca Cloud, Bambu Cloud, cloud print services) are used only
  if you sign in to them or choose them.
- Your settings, profiles and logs stay in a folder on your computer.

## What is off until you turn it on

- **Cloud sign-in.** You are signed out of Orca Cloud and Bambu Cloud until
  you sign in.
- **Preset sync to Orca Cloud.** "Auto sync user presets" is off by default
  and needs an Orca Cloud sign-in.
- **Plug-ins.** No plug-ins are installed. The Bambu Network plug-in and
  plug-ins from the Orca Cloud plug-in hub are downloaded only when you choose
  to install them.
- **Network access during first-run setup.** Tinman treats stealth mode as on
  until you finish the setup wizard, so it makes no update or cloud requests
  before then.

**On by default after setup:** the automatic update and profile checks below.
Stealth mode is off unless you tick it in the setup wizard or in
Preferences > Online > Stealth mode.

## Network connections

### Your printers

When you add a printer and send a job, check its status or open its camera,
Tinman connects directly to the address you entered (or picked from a local
network search that you start). This includes Klipper/Moonraker, FibreSeek,
OctoPrint, PrusaLink, Duet, Bambu Lab printers in LAN mode and the other
supported printer types. Tinman identifies itself to Klipper/Moonraker
printers by name and version.

Some printer connection types are cloud services run by other companies:
Prusa Connect, SimplyPrint, Obico (app.obico.io) and 3DPrinterOS. If you
choose one, your print jobs go to that service and its privacy policy applies.

### Update and profile checks (skipped in stealth mode)

At startup, Tinman:

- asks GitHub (`api.github.com`) for the list of Tinman's releases and
  compares them with the version you have. The request carries no install ID
  and nothing about your computer, only a user agent naming Tinman and its
  version. GitHub sees your IP address, as with any web request, and GitHub's
  privacy terms apply. The Microsoft Store version skips this check, because
  the Store updates it.
- asks the OrcaSlicer project's update server
  (`check-version.orcaslicer.com`) for updated printer and filament profiles. It repeats
  this for a printer brand when you switch to one of its printers, and when
  you rerun the setup wizard it sends the printer brands Tinman knows with the
  profile version installed for each. Profile updates are data files. Tinman
  asks before installing them, except updates the server marks as required,
  which install with a notice.
- asks Bambu Lab's server (`api.bambulab.com`, or `api.bambulab.cn` for the
  China region) for updated Bambu printer data, and, if the Bambu Network
  plug-in is installed, for a newer version of that plug-in.

Help > Check for Updates asks GitHub on request, also in stealth mode.
Tinman never downloads or installs a new version of itself: when there is a
newer release, the update dialog opens its GitHub page in your web browser.
In the Microsoft Store version, Help > Check for Updates opens Tinman's page
in the Microsoft Store instead.

### Cloud accounts (only if you sign in)

- **Orca Cloud** is the OrcaSlicer project's service (`orcaslicer.com`), not
  Tinman's. If you sign in, Tinman uses it for sign-in, for preset sync if you
  turn that on, for the Orca Cloud pane on the Home tab, and for its plug-in
  hub. The OrcaSlicer project's privacy terms apply. During a cloud sign-in,
  Tinman runs a small local web server to receive the sign-in result.
- **Bambu Cloud** works through the Bambu Network plug-in, a closed-source
  library from Bambu Lab that Tinman downloads from Bambu Lab when you choose
  to install it. Bambu Lab's privacy terms apply. Tinman always switches off
  the plug-in's telemetry setting. What else the plug-in sends is decided by
  Bambu Lab and cannot be seen in Tinman's code.

Stealth mode signs you out of these services and blocks their requests,
including the Orca Cloud pane and plug-in hub. LAN connections to your
printers keep working.

### Plug-ins

Plug-ins are code that runs inside Tinman. Plug-ins from the Orca Cloud hub
are downloaded from Orca Cloud, and the Python packages they need are fetched
from the Python Package Index (PyPI) by the bundled `uv` tool. In stealth
mode the hub is blocked and `uv` installs only packages it already has.

### Other things you start yourself

- Links to help pages, the tuning guide, GitHub releases and issue forms open
  in your web browser.
- "Open in slicer" links on model websites (the `prusaslicer://`,
  `bambustudio://`, `cura://` and `orcaslicer://` link types) make Tinman
  download that model from the website.
- Preferences > Online > Network test contacts the services it lists to test
  your connection.
- On Windows, if the Microsoft WebView2 Runtime is missing, Tinman asks
  before downloading Microsoft's installer.

## Crash reports and logs

Tinman does not send crash reports or usage data anywhere. It writes logs,
and on Windows crash logs, to the `log` folder inside its data folder and
keeps the 30 most recent. They stay on your computer unless you attach them
to a bug report yourself.

## Data stored on your computer

Tinman keeps its data in one folder:

- Windows: `%APPDATA%\Tinman`. The Microsoft Store version uses the same real
  folder, so it stays after you uninstall the app.
- macOS: `~/Library/Application Support/Tinman`
- Linux: currently `~/.config/OrcaSlicer` (or `OrcaSlicer` under
  `$XDG_CONFIG_HOME`), the same folder OrcaSlicer uses.
- A portable install uses a `data_dir` folder next to the app instead, if one
  exists.

The folder holds your settings, presets, printer connections, downloaded
profile updates, plug-ins and logs. Printer addresses, Bambu LAN access codes,
API keys and passwords you enter for printers are saved there in plain text
(in `OrcaSlicer.conf` and the `physical_printer` folder), and Tinman uses them
only to connect to the printer or service you entered them for. Earlier
Tinman versions saved a random install ID in `.orcaslicer_machine_id` and in
the settings file. Tinman no longer creates, reads or sends it, and you can
delete that file.

The Orca Cloud sign-in token is kept in Windows Credential Manager or the
macOS Keychain; on Linux it is kept in an encrypted file in the data folder by
default (Preferences can switch either way).

To remove everything, delete the data folder after uninstalling Tinman.

## Children

Tinman is a tool for 3D printing. It does not collect information about
anyone, including children.

## Changes and contact

Changes to this policy are made in this file, and its history is public in the
repository. Questions can be asked through the project's GitHub issues:
https://github.com/Tinman-FP/Tinman/issues
