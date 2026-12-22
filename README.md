# TCRcloneBrowser: rclone Remote Browser for Total Commander

[![Build](https://github.com/michal-ruzicka/TCRcloneBrowser/actions/workflows/build.yml/badge.svg)](https://github.com/michal-ruzicka/TCRcloneBrowser/actions/workflows/build.yml)
[![GitHub Sponsors](https://img.shields.io/badge/Sponsor-GitHub%20Sponsors-ea4aaa?style=flat&logo=githubsponsors&logoColor=white)](https://github.com/sponsors/michal-ruzicka)
[![Ko-fi](https://img.shields.io/badge/Tip-Ko--fi-FF5E5B?style=flat&logo=kofi&logoColor=white)](https://ko-fi.com/michal_ruzicka)
[![Revolut](https://img.shields.io/badge/Pay-Revolut-191C1F?style=flat&logo=revolut&logoColor=white)](https://revolut.me/ruzicka_michal)

**A [Total Commander](https://www.ghisler.com/) File System plugin (WFX)
that lets you browse the remotes of your [rclone](https://rclone.org)
configuration - Google Drive, OneDrive, S3, SFTP, WebDAV and the other
backends rclone supports - and copy files from them, right in Total
Commander's panels.**

It is a sibling of
[TCResticBrowser](https://github.com/michal-ruzicka/TCResticBrowser) and
shares its design: read-only, the official command-line program doing the
actual work, passwords kept in protected memory only, and reproducible
builds.

### Key Features

- **Read-only by design.** The plugin exports no function that could change
  a remote: no upload, delete, rename or mkdir. `F5`, `F3` and `Ctrl+Q` copy
  or show a file; everything else is refused.
- **No rclone server, nothing listening.** Every listing and every copy is
  its own `rclone lsjson` or `rclone cat` process, talking to the plugin over
  pipes. The plugin never starts `rclone rcd`, `serve` or `mount`, so no
  local port is opened that other programs on the computer could reach.
- **Several rclone configuration files**, each under an alias of your
  choice, each a top-level folder in the plugin. Without any setting the
  plugin shows the one rclone uses itself.
- **No secrets in the plugin's settings.** Remotes, with their tokens and
  keys, stay in your `rclone.conf`; the plugin's INI only points to it.
- **Encrypted configuration files** are supported: the plugin asks for the
  password when rclone needs it, or lets rclone run a password command you
  name (your own `%RCLONE_PASSWORD_COMMAND%` included). A typed password is kept encrypted in memory,
  in pages locked against paging and left out of crash dumps where Windows
  allows it, for 30 minutes by default, and handed only to the rclone
  process that needs it.
- **Optional diagnostic log**, off by default, that never contains a
  password.
- **Connection log toolbar** in Total Commander, with a Disconnect button
  that forgets every remembered password.

**Project page:** <https://github.com/michal-ruzicka/TCRcloneBrowser> - source
code, releases and issue tracker.

**Binary releases:** <https://github.com/michal-ruzicka/TCRcloneBrowser/releases>

**Support:** If you find this plugin useful, consider supporting its development.

- <https://github.com/sponsors/michal-ruzicka> - GitHub Sponsors (GitHub account needed).

  [![GitHub Sponsors](https://img.shields.io/github/sponsors/michal-ruzicka)](https://github.com/sponsors/michal-ruzicka)

- <https://ko-fi.com/michal_ruzicka> - Buy me a coffee with no specific account needed, card payment is possible.

  [![ko-fi](https://ko-fi.com/img/githubbutton_sm.svg)](https://ko-fi.com/michal_ruzicka)

- <https://revolut.me/ruzicka_michal> - Donate via Revolut, debit/credit card or Apple Pay.

  [![Revolut.Me](Revolut.Me.png)](https://revolut.me/ruzicka_michal)

## Installation

The plugin needs `rclone.exe` 1.75.1 or newer (see
[Getting rclone](#getting-rclone) below). The recommended way to install the
plugin itself is the **Total Commander auto-installer:**

1. **Download** `TCRcloneBrowser.vX.Y.Z.zip` from the [**latest release**](https://github.com/michal-ruzicka/TCRcloneBrowser/releases).
2. In Total Commander, **navigate to the ZIP** file and press **Enter**.
3. TC detects the bundled `pluginst.inf` and asks whether to install the
   plugin - **confirm** (default folder: `plugins\wfx\TCRcloneBrowser`).
4. Optional: copy `TCRcloneBrowser.sample.ini` from the plugin folder to
   `%APPDATA%\GHISLER\TCRcloneBrowser.ini` and edit the copy (see
   [Configuration](#configuration)). Without it the plugin shows one folder,
   `DefaultConfig`, with the remotes of your default `rclone.conf`.
5. Open **Network Neighborhood** (`\\\` in the command line, or the `\`
   drive button -> Network) and enter **TCRcloneBrowser**.

If you prefer to install manually, unzip the archive into a persistent
folder (for example `C:\Tools\TCRcloneBrowser\`) and add `TCRcloneBrowser.wfx`
(32-bit TC) or `TCRcloneBrowser.wfx64` (64-bit TC) under **Configuration ->
Options -> Plugins -> File system plugins -> Configure -> Add**.

> Upgrading replaces the plugin and `TCRcloneBrowser.sample.ini`, never your
> settings: the release ZIP contains no `TCRcloneBrowser.ini`.

### Getting rclone

- **Official website and documentation:** <https://rclone.org>
- **Download for Windows:** <https://rclone.org/downloads/>
  (`rclone-v<version>-windows-amd64.zip`, or `windows-386` on 32-bit
  Windows), or `winget install Rclone.Rclone`.

Put `rclone.exe` next to the plugin, anywhere in `PATH`, or name it with
`RclonePath`. Set up your remotes with `rclone config` as usual; the plugin
uses them as they are. The plugin checks the version of `rclone.exe` before
it uses it (once per file, again after the file is replaced) and refuses an
older one with a message saying so. An `rclone.exe` that does not answer
within a minute is refused too; `ESC` ends the wait sooner.

### Verifying Releases

Each release ZIP is accompanied by a detached GPG signature file
(`TCRcloneBrowser.vX.Y.Z.zip.asc`). Before installing, verify that the
archive has not been tampered with:

```
gpg --keyserver keys.openpgp.org --recv-keys 489C5EC80FD62BE89E59B4F719C13E8CE0F5DB61
gpg --verify TCRcloneBrowser.vX.Y.Z.zip.asc TCRcloneBrowser.vX.Y.Z.zip
```

The full fingerprint of the signing key is
`489C 5EC8 0FD6 2BE8 9E59  B4F7 19C1 3E8C E0F5 DB61`.

#### Reproducible Builds

Every release is built from a pinned, identical toolchain, so the same
source code always produces byte-for-byte identical binaries: you can build
the plugin yourself and compare the SHA-256 of the ZIP with the released one
or with the [CI build log](https://github.com/michal-ruzicka/TCRcloneBrowser/actions)
of the release commit. Details are in
[Reproducible Builds](CONTRIBUTING.md#reproducible-builds).

## Usage

```
\\\TCRcloneBrowser\                      one folder per configuration file
\\\TCRcloneBrowser\<alias>\              the remotes of that file
\\\TCRcloneBrowser\<alias>\<remote>\...  the folders and files of a remote
```

- **Enter** opens a folder; on a file, Total Commander copies it to a
  temporary folder and opens it.
- **F5** copies files and whole folders, **F3** and **Ctrl+Q** show a file.
  A copy is written to a temporary file next to the target and replaces the
  target only when rclone has delivered all of it.
- **Alt+Enter** on a configuration folder shows its file and how its
  password is given.
- **Ctrl+R** reads a folder again. A folder you enter again within
  `ListingCacheSeconds` (5 minutes by default) is shown from memory at once,
  without running rclone - on S3, listing a large folder can take rclone a
  request per file. The plugin cannot tell a refresh from entering a folder,
  so it takes a folder listed twice in a row for a refresh: `Ctrl+R` always
  reads it anew. With both panels in the plugin, a `Ctrl+R` right after the
  other panel was read may need pressing twice. The connection log says
  when a folder is shown from memory. A folder of more than 20,000 entries
  is never kept.
- **ESC** stops a listing or a copy that takes long; rclone and everything
  it started are ended.

Remotes come from the configuration file only: remotes defined in
`RCLONE_CONFIG_<NAME>_*` environment variables and on-the-fly remotes such
as `:s3,provider=...:` are not shown. The plugin removes every `RCLONE_*`
variable from the environment of the rclone it starts, so settings meant for
your own command line cannot change what the plugin does.

### Encrypted Configuration Files

When rclone reports that a configuration file is encrypted, the plugin asks
for its password in Total Commander's password dialog (titled
`<alias> - rclone config password`, so password managers that pick an entry
by the window title can fill it in). A refused password is asked for again,
up to three times; the prompt points out a leading or trailing space, a line
break or an invisible character in what was refused.

An accepted password is remembered for `PasswordTimeoutSeconds` (30 minutes
by default):

- encrypted with `CryptProtectMemory` (only Total Commander's own process can
  decrypt it), in memory locked against paging and excluded from Windows
  Error Reporting dumps;
- given to rclone only in the `RCLONE_CONFIG_PASS` environment variable of
  the one rclone process that needs it, never on a command line;
- forgotten when the timeout expires, when you enter the
  **🗑 Forget N Passwords** entry at the top of the plugin's root, when you
  press **Disconnect** in the connection toolbar, and when Total Commander
  exits.

Instead of typing it you can name a **password command** for a
configuration (see [Configuration](#configuration)): rclone runs it itself
(`--password-command`), and the plugin never sees the password. rclone has
no option to read the password from a file, so the plugin offers none
either: keep the password encrypted and let the command decrypt it, for
example with GnuPG:

```ini
[Config: Work]
PasswordCommand="C:\Program Files\GnuPG\bin\gpg.exe" --decrypt --batch --quiet --no-verbose --output - "%APPDATA%\rclone\rclone.conf.password.asc"
```

rclone starts the command itself, not through `cmd.exe`: a redirection such
as `2>nul` would reach the program as an argument. rclone keeps the
command's error output apart anyway and shows it only when the command
fails. The plugin ends everything rclone started when rclone ends, so a
`gpg-agent` that `gpg` starts on its own may end with it and forget the
cached passphrase; start the agent beforehand (Kleopatra, or
`gpg-connect-agent /bye`).

If you set `RCLONE_PASSWORD_COMMAND` for rclone already, take it over with
`PasswordCommand=%RCLONE_PASSWORD_COMMAND%`: the plugin passes no `RCLONE_*`
variable on to rclone by itself.

### Connection Log

Total Commander shows the plugin's FTP-style connection toolbar once a
configuration is first used: a log of what the plugin does (remotes and
folders listed, files copied, passwords accepted, refused and forgotten)
and a **Disconnect** button that forgets all remembered passwords and
listings. Set `ConnectionLog=no` to keep the toolbar away.

## Configuration

The plugin works without any configuration. To change something, copy
`TCRcloneBrowser.sample.ini` to `TCRcloneBrowser.ini` in one of these places
(the first that exists is used, they are not merged):

1. the folder of Total Commander's `wincmd.ini` (for a portable Total
   Commander),
2. `%APPDATA%\GHISLER\` (per user),
3. the plugin folder (for all users).

The file is read again on every operation; there is nothing to restart.
Save it as UTF-8. **It must not contain secrets, and it holds no remotes:**
those stay in rclone's own configuration files.

```ini
[Settings]
;RclonePath=C:\Tools\rclone\rclone.exe
;RootName=RClone
;PasswordTimeoutSeconds=1800
;PasswordTimeoutResetOnUse=no
;ListingCacheSeconds=300
;ConnectionLog=yes

[Logging]
;LogPath=%TEMP%\TCRcloneBrowser.log

[Configs]
;DefaultConfig=%APPDATA%\rclone\rclone.conf
;Work=D:\Work\rclone-work.conf

;[Config: DefaultConfig]
;PasswordCommand=%RCLONE_PASSWORD_COMMAND%
;ServerModTime=s3_*
;ConnectTimeoutSeconds=10
;LowLevelRetries=1

;[Config: Work]
;PasswordCommand="C:\Program Files\KeePassXC\keepassxc-cli.exe" show --no-password -k "C:\Keys\cloud.keyx" -a password "C:\Keys\cloud.kdbx" rclone
```

- **`[Configs]`**: one line per rclone configuration file,
  `<alias>=<path>`; each alias becomes a folder. Paths are full paths or
  relative to the plugin folder, environment variables are expanded, and the
  file must exist. Without any line, the folder `DefaultConfig` shows the
  configuration file rclone finds itself (not the one `RCLONE_CONFIG`
  names: write `DefaultConfig=%RCLONE_CONFIG%` for that).
- **`[Config: <alias>]`**: `PasswordCommand` is a program rclone runs to get
  the password of an encrypted file (`rclone --password-command`); write a
  command line with arguments the way rclone splits it: a field with spaces
  in double quotes, a quote inside them as `""`. Environment variables are
  expanded; one that is not set makes the configuration unusable. Without
  it, the plugin asks. `ServerModTime=<remotes>` shows, for the remotes
  named, the time each file was stored on the server instead of its own
  modification time (`rclone --use-server-modtime`): on S3 and Swift,
  rclone otherwise reads that time with a request per file, so listing a
  folder of a thousand files takes tens of seconds. `<remotes>` are names
  separated by commas, with `*` and `?` as wildcards, case ignored
  (`ServerModTime=s3_*`); `yes` means all remotes of the file. Copied files
  then get the upload time. Only the plugin's rclone runs are affected.
  `NoModTime=<remotes>` reads no time at all (`lsjson --no-modtime`): files
  show without a date and copies get the time of the copy.
  `ConnectTimeoutSeconds` and `LowLevelRetries` (`--contimeout`,
  `--low-level-retries`) make an unreachable server fail in seconds rather
  than minutes. For Google Drive, `DriveSkipGdocs`, `DriveSkipShortcuts`,
  `DriveSharedWithMe`, `DriveTrashedOnly` (yes/no) and
  `DriveExportFormats=docx,xlsx,pdf` switch the `--drive-*` option of that
  name; give one configuration file a second alias to browse it both ways.
  These settings switch a fixed list of rclone options; free-form options
  are not accepted.
- **`RclonePath`**: which `rclone.exe` to use; without it, the one next to
  the plugin, then the first in `PATH`. The current folder of Total
  Commander is never searched.
- **`RootName`**: the name in Network Neighborhood. Total Commander asks for
  it only while installing the plugin, so set it before installing, in
  `%APPDATA%\GHISLER\TCRcloneBrowser.ini`.
- **`PasswordTimeoutSeconds`**, **`PasswordTimeoutResetOnUse`**: how long a
  typed password is remembered (0: until Total Commander exits), and whether
  every use starts the interval again.
- **`ListingCacheSeconds`**: how long a folder listing is kept, to show a
  folder entered again from memory and to tell files from folders when
  copying (0: always ask rclone).
- **`LogPath`**: a diagnostic log, off by default. It records every rclone
  command line, exit code, duration and error output, file and folder names,
  and of a typed password only its length. Passwords never appear on an
  rclone command line, so they never appear in the log.

The sample file explains every setting in detail.

## Limits

- A folder of more than 1,000,000 entries (200,000 in 32-bit Total
  Commander) is not listed; the plugin says so.
- Names that cannot be a Windows file name are left out of listings: not
  valid UTF-8, holding `\` or `/`, only dots and spaces, or longer than 259
  characters (765 bytes in UTF-8). Remotes named with a single letter are
  left out too: rclone on Windows reads `C:` as the drive.
- Copying refuses a target path with a name Windows stores differently
  (`a:b`, `CON`, `name.`, `name `) or with a bidi override, also in the
  folders Total Commander creates for a copied folder.
- At most 8 typed passwords (of different configuration files) are
  remembered at once; the oldest is forgotten first, and the connection log
  says so.
- An rclone run that prints nothing for 30 minutes is stopped as hung.
- `TCRcloneBrowser.ini` is read up to 4 MiB; a larger file, or one holding
  a NUL character, is ignored.

## Security Notes

- Everything rclone prints - file names included - comes from the remote
  and is treated as untrusted: the JSON reader is strict, names that are not
  valid UTF-8 or contain path separators are left out of listings, and a
  name Windows would read differently (`a:b`, `CON`, `name.`) is never
  written to disk.
- The plugin copies a path only after rclone confirmed it is a file:
  `rclone cat` of a folder would write all the files below it into one.
- rclone runs hidden, in a job object that ends it and everything it started
  when the plugin stops it, with only its pipes inherited, in its own folder
  rather than in Total Commander's current one.
- Remotes are never changed, but rclone itself may update your local
  `rclone.conf` while reading, as it does when run on its own: a refreshed
  OAuth token (Google Drive, OneDrive, Dropbox...) is saved there,
  encrypted again when the file is encrypted.
- What the plugin cannot protect: rclone itself, and the password command
  you name, run with your rights; the remotes' tokens are as safe as your
  `rclone.conf` (encrypt it). A secret written into `PasswordCommand`
  itself would appear in the log, which records the command.

## External Dependencies

- **Windows** - the plugin imports only `KERNEL32.dll` and `CRYPT32.dll`
  (for `CryptProtectMemory`) and links the C runtime statically, so no Visual
  C++ Redistributable is needed.
- **[rclone](https://rclone.org)** ([github.com/rclone/rclone](https://github.com/rclone/rclone),
  MIT License) - run as an external `rclone.exe` process, never linked in.
- **Total Commander** - the plugin implements the
  [WFX plugin interface](https://www.ghisler.com/plugins.htm) by Christian
  Ghisler; the interface declarations are in `src/fsplugin.h`.

rclone's output is JSON (`lsjson`, `listremotes --json`, `--use-json-log`);
the plugin reads it with its own strict, read-only JSON reader (`src/json.c`,
shared with TCResticBrowser, where the reasons and its testing are described
in detail), so the code that parses data from the remote inside Total
Commander's process stays small enough to read in full.

## Contributing

Build instructions, repository layout and architecture notes live in
[CONTRIBUTING.md](CONTRIBUTING.md); the technical specification and the
project's rules for contributors and coding agents are in
[CLAUDE.md](CLAUDE.md).

## License

MIT License - see [LICENSE.md](LICENSE.md). Release notes are in
[CHANGELOG.md](CHANGELOG.md).

TCRcloneBrowser started from the code of
[TCResticBrowser](https://github.com/michal-ruzicka/TCResticBrowser), itself a
fork of [Restic WFX Plugin](https://github.com/goldfix/Restic_WFX_Plugin) by
Pietro Partescano ([@goldfix](https://github.com/goldfix)). Parts of that
original code are still in use here (starting the command-line program,
reading the INI file, keeping passwords in memory, tests), which is why the
license names Pietro Partescano as a copyright holder too.
