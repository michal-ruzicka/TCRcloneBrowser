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
  its own `rclone lsjson` or `rclone cat` process (and `rclone size` or
  `rclone about` when you ask for them; all the commands are under
  [Security Notes](#security-notes)), talking to the plugin over pipes. The
  plugin never starts `rclone rcd`, `serve` or `mount`, so no local port is
  opened that other programs on the computer could reach.
- **Several rclone configuration files**, each under an alias of your
  choice, each a top-level folder in the plugin. Without any setting the
  plugin shows the one rclone uses itself.
- **No secrets in the plugin's settings.** Remotes, with their tokens and
  keys, stay in your `rclone.conf`; the plugin's INI only points to it.
- **Encrypted configuration files** are supported: the plugin asks for the
  password when rclone needs it, or lets rclone run a password command you
  name (your own `%RCLONE_PASSWORD_COMMAND%` included). A typed password is
  kept encrypted in memory, in pages locked against paging and left out of
  crash dumps where Windows allows it, for 30 minutes by default, and handed
  only to the rclone process that needs it.
- **S3 and B2 as of an earlier time:** `Alt+Enter` in a remote opens a dialog
  for a date and time, and goes to the same folder as it was then (rclone's
  `--s3-version-at`, `--b2-version-at`), telling whether the bucket keeps
  earlier versions at all. On a file, **File versions** lists every version
  of it, named by the time it was stored, to view or copy; **Deleted files**
  lists the files deleted from a folder and when. On a folder, **File
  versions** shows which files in it have earlier versions. All of it works
  through an `alias` or an encrypted (`crypt`) remote too. See
  [Earlier Versions](#earlier-versions-altenter).
- **Properties (`Alt+Enter`)** of a file: its size, times, MIME type,
  storage class, hashes where the remote stores them, and its metadata; of
  a folder, the size of everything below it (**Size**), and the space of the
  remote (**Space**); and the `rclone` command that lists the same item, to
  copy into a terminal. See [Properties](#properties-altenter).
- **Lists as CSV files** of file versions, of deleted files and of your
  remotes. See [Lists as CSV Files](#lists-as-csv-files).
- **Optional diagnostic log**, off by default, that never contains a
  password.
- **Connection log toolbar** in Total Commander, with a Disconnect button
  that forgets every remembered password.

![TCRcloneBrowser shown in action on demo `rclone` config](TCRcloneBrowser.gif)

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
\\\TCRcloneBrowser\                            one folder per configuration file
\\\TCRcloneBrowser\<alias>.rclone-config.url   a shortcut to that file
\\\TCRcloneBrowser\<alias>\                    the remotes of that file
\\\TCRcloneBrowser\<alias>\remotes.csv         a list of them
\\\TCRcloneBrowser\<alias>\<remote>\...        the folders and files of a remote
```

- **Enter** opens a folder; on a file, Total Commander copies it to a
  temporary folder and opens it.
- **`<alias>.rclone-config.url`** is an internet shortcut to the configuration
  file of that alias, dated as the file: `Enter` opens the file with the
  program Windows has for it (for `.conf` it may ask which), `F5` saves the
  shortcut, and the [TCWebView](https://github.com/michal-ruzicka/TCWebView)
  lister plugin (newer than 1.0.0, which shows nothing for `.conf`) follows
  it in `F3` and `Ctrl+Q`. It is listed when the file exists and holds only
  its path. The file itself may hold passwords and tokens, so mind where you
  open it; an encrypted one is better changed with `rclone config`. After a
  change press `Ctrl+R` in the folders you had open.
- **F5** copies files and whole folders, **F3** and **Ctrl+Q** show a file.
  A copy is written to a temporary file next to the target and replaces the
  target only when rclone has delivered all of it.
- **Alt+Enter** on a configuration folder shows its file and how its
  password is given; inside a remote it opens the
  [properties](#properties-altenter) of the folder or file, and in an S3 or
  B2 remote shows it [as of an earlier time](#earlier-versions-altenter) and
  leads to the versions of its files and to the deleted ones.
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

### Properties (`Alt+Enter`)

`Alt+Enter` on a folder or file inside a remote opens its properties. On
top, the details:

- **of a file**, as `rclone lsjson --stat --metadata` reads them: size,
  modification time, MIME type, storage class (`STANDARD`, `GLACIER`...),
  and the metadata the remote keeps (on S3 `content-type`, `btime`, the
  `x-amz-meta-*` values...). Hashes too on remotes that store them (`s3`,
  `b2`, `azureblob`, `swift`, `drive`, `onedrive`, `dropbox`, `box`,
  `pcloud`): elsewhere rclone would read the whole file to compute one. In
  a folder as of a time, or on a version, it is the file as it was then.
  Metadata is whatever whoever stored the file wrote: control characters,
  invisible ones and those that change the order text is shown in appear as
  `?`, and each value is cut after 1 KB.
- **of the remote itself** (`Alt+Enter` on it): its type, for an alias the
  remote it leads to, for a `crypt` remote over S3 or B2 the one it stores on,
  and the service where the type has such a setting: the S3 provider, the
  WebDAV vendor, the kind of OneDrive.
- **of a folder**: its path; **`Size`** counts the files below it and their
  size (`rclone size`, which lists every folder below it: on a large bucket
  that takes long). **`Space`**, on a folder or file, reads the space of the
  remote (`rclone about`: quota, used, free, trash), which S3 and B2 do not
  tell. Both run while the dialog stays open, and the same button (`Stop`)
  ends them; closing the dialog ends them too.

Below follows the remote [as of an earlier time](#earlier-versions-altenter),
where it is offered; elsewhere the dialog says why not. `Copy path` copies
the path of that folder in Total Commander.

At the bottom stands **the item on the rclone command line**, to paste into a
terminal with `Copy command`:

```
rclone --config "C:\Users\me\demo.conf" lsl "s3_demo:demo-bucket/demo-dir" --s3-versions --max-depth 1
```

- `--config` is left out when rclone finds the file by itself:
  `%APPDATA%\rclone\rclone.conf`, unless `RCLONE_CONFIG` is set or an
  `rclone.conf` lies next to the plugin's `rclone.exe`.
- A folder on S3 or B2 gets `--s3-versions` or `--b2-versions`; a file does
  not, because rclone lists no earlier versions for the path of a single file.
  Inside a folder as of a time, on a version and on a deleted file the command
  has that time instead (`--s3-version-at`, `--b2-version-at`).
- A folder gets `--max-depth 1` at the end, as the panel shows one folder at
  a time; without it `lsl` lists everything below. `lsl` prints files only, so
  a folder that holds just folders (the buckets of an S3 remote) comes out
  empty: `rclone lsf` in its place names the folders too.
- An encrypted configuration makes rclone ask for its password; the command
  never contains one, nor your `PasswordCommand`.
- Names come from whoever stored the files. For a path with `"`, `%`, `$`,
  `` ` ``, a typographic double quote or an invisible character there is no
  command: `cmd.exe` or PowerShell could run a part of it.

### Earlier Versions (`Alt+Enter`)

S3 buckets with versioning, and B2 buckets, keep the earlier versions of
what was changed or deleted. rclone shows a remote as it was at a given
time (`--s3-version-at`, `--b2-version-at`), and so does the plugin, in a
folder named after the remote and the time: local time, to the millisecond
S3 and B2 record (shown only when not 0), and the zone, so that the hour
repeated when clocks go back still names one moment:

```
\\\TCRcloneBrowser\<alias>\<remote> [2026-12-01 14.30.00 +0100]\<bucket>\...
\\\TCRcloneBrowser\<alias>\<remote> [2026-12-01 14.30.00.250 +0100]\<bucket>\...
```

The folder shows everything stored up to the end of that millisecond.
Typed by hand, the zone may be left out (`[2026-12-01 14.30.00]`): it is
then local time by Windows' rules.

- **`Alt+Enter`** on a folder or file inside the remote opens its
  properties, below the details: type the date and time (`2026-12-01`,
  `2026-12-01 14:30`, with seconds and milliseconds `2026-12-01 14:30:05.250`,
  and optionally a zone: `+01:00`, `-0500`, `Z`; without one it is local
  time), and it shows the folder that holds them. **`Go to folder`** (also
  `Enter`) has Total Commander open it, **`Copy path`** copies the path (paste
  it above the panel's file list or after `cd `). An empty time names the
  remote as it is now; from a folder as of a time, that time is proposed, else
  the current time.
- The dialog says whether the bucket keeps earlier versions: for an S3
  bucket the plugin asks rclone (`rclone backend versioning`, read only - see
  below). In a bucket that never had versioning there is nothing earlier to
  show, so the time, `File versions` and `Deleted files` are disabled. They
  stay enabled where versioning was suspended (older versions may be left),
  where rclone could not read it, and at the root of a remote with several
  buckets. A `<remote> [<time>]` path typed by hand is not checked: such a
  bucket then shows what is there now, less what was added since.
- Folders that held nothing at that time are left out. rclone lists a folder
  as soon as any version was ever stored below it, so the plugin reads
  everything below the folder once more to tell (`rclone lsjson -R`). On a
  large folder it gives up after 5 seconds and shows all of them. The buckets
  at the root of a remote are always all shown.
- Browse, view (`F3`) and copy (`F5`) there as anywhere else; rclone itself
  refuses to change anything in this mode.
- Offered by default for remotes of type `s3` and `b2`, for an `alias`
  that leads to one (rclone tells: `rclone backend features`), and for a
  [`crypt` remote that stores on one](#encrypted-remotes-crypt-over-s3-or-b2).
  `VersionAt=` in `[Config: <alias>]` names the remotes instead, of any type,
  or `no` for none (see [Configuration](#configuration)).
- Total Commander does not let a plugin change the panel's folder from
  *Properties*, so `Go to folder` uses the message other tools change its
  folders with (`WM_COPYDATA` with the `CD` command), as TCResticBrowser
  does; should a version of Total Commander not react to it, use
  `Copy path`.

`rclone backend versioning` *sets* a bucket's versioning when given one
more argument. The plugin builds this command line from fixed text and the
bucket's name, quoted as one argument after `--`, and nothing else; the
tests check that no argument ever follows it.

#### Encrypted Remotes (`crypt`) over S3 or B2

A `crypt` remote encrypts the names and contents of files and stores them on
another remote, for example in a bucket (`rclone.conf`, passwords as
`rclone config` writes them):

```ini
[s3_demo]
type = s3
provider = AWS
access_key_id = ...
secret_access_key = ...
region = eu-central-1

[s3_demo_crypt]
type = crypt
remote = s3_demo:demo-bucket/encrypted
password = ...
password2 = ...
```

`s3_demo_crypt` then works like `s3_demo`, with names and contents decrypted:
an earlier time, `File versions` and `Deleted files`, without any setting of
the plugin. It also works through an `alias` on either side, and with
encrypted, obfuscated or plain names (`filename_encryption`). The plugin finds
out what the remote stores on from the settings of the remotes (`rclone config
redacted`), of which it keeps only their types, providers and what they lead to.

- Whether the bucket has versioning is read from the remote underneath
  (`s3_demo:demo-bucket`). When `remote =` names no bucket, or is a connection
  string (`s3_demo,option=value:`), the dialog says that it cannot tell. In a
  bucket without versioning, an earlier time then shows what is there now,
  less what was added since.
- Other remotes that store on another one (`chunker`, `combine`, `union`...)
  are not followed. [`VersionAt`](#configuration) can name them for an earlier
  time; the versions of their files are not listed. It replaces the automatic
  choice, so name the others you use too: `VersionAt=s3_*, my_union`.

#### The Versions of a File

On a file, the dialog's **`File versions`** button goes to the folder of
that file's versions: the file's own path followed by `\`
(`...\<bucket>\docs\report.docx\`), as in TCResticBrowser. You can also
type that path yourself. rclone lists the folder with its earlier versions
(`--s3-versions`, `--b2-versions`), and the plugin keeps those of this file,
named by the time each was stored, then the file's name:

```text
2026-07-01 11.00.00.000 +0200 report.docx      3 072   01.07.2026 11:00
2026-12-01 13.00.00.250 +0100 report.docx      4 096   01.12.2026 13:00
latest report.docx                             5 120   20.12.2026 10:30
```

- Where there is also a folder named like the file (see [Limits](#limits)),
  or the folder it is in was not listed lately, the button goes to the same
  versions under `<remote> [versions]` instead.
- View (`F3`) or copy (`F5`) a version like any file: the plugin copies the
  file as of the version's time, so the name you copy to is the version's
  name; rename it as you like.
- `Alt+Enter` on a version proposes its time, to the millisecond: `Go to
  folder` then shows the whole folder as it was when this version was
  stored.
- The times are when each version was stored (the server's, as
  `--use-server-modtime` gives them, without a request per version);
  `NoModTime` leaves the date column empty. On B2 the latest version shows
  its modification time.
- When the file was deleted (an S3 deletion marker) is listed as
  `<time> (deleted) <file>`, dated then. It holds no data: copied, it is an
  empty file of that name and date, so that copying a whole folder does not
  stop at it. `Alt+Enter` on it proposes the millisecond before, to see the
  folder as it was last. A file deleted and stored again has its `latest`
  entry after it.
- A file deleted since has no `latest` entry; reach its versions from
  [the folder's deleted files](#deleted-files), or from a folder as of a
  time when it still existed (`Alt+Enter` there offers `File versions`
  too), or type `<file>\` after the folder.
- rclone lists every version of every file in that folder to find them,
  which on a folder with many files and versions takes a while; the result
  is kept like a folder's listing (`ListingCacheSeconds`).
- Only for remotes of type `s3` and `b2`, and `alias` and `crypt` remotes over
  one, that `VersionAt` offers. Elsewhere a file's path stays a file.
- rclone lists S3's deletion markers (`--s3-version-deleted`) as empty
  versions. To tell them from a version that is empty, the plugin lists the
  folder twice, without and with them: what only the second listing has is
  a marker. A version stored empty between the two would be taken for one.
  B2 hides the files it marks deleted from rclone's listing altogether, so
  there is no deletion time on B2.

#### Files With Earlier Versions

On a folder, a bucket or the remote itself, **`File versions`** goes to the
folder under `<remote> [versions]`:

```
\\\TCRcloneBrowser\<alias>\<remote> [versions]\<bucket>\docs\
```

It lists only the files that have earlier versions, deleted ones included,
and the folders that hold such files. Each file is shown as a folder, dated as
its newest version; inside are its versions, as above. `F5` on a folder there
copies every version of the files in it, each file's in a folder of its own.
A deletion marker becomes an empty file.

It costs one `rclone lsjson --s3-versions` of the folder and one of everything
below it, to leave out folders without earlier versions (with the same limit
of 5 seconds, after which all are shown; the buckets of a remote always are).

#### Deleted Files

On a folder (or a file, for its folder), the dialog's **`Deleted files`**
button goes to the files deleted from it: the folder under
`<remote> [deleted]`:

```
\\\TCRcloneBrowser\<alias>\<remote> [deleted]\<bucket>\docs\
```

It lists every file without a latest version, as its last version: its size,
dated when it was deleted (S3; on B2 when its last version was stored), and
the folders that hold deleted files (all folders, when telling them apart
takes more than 5 seconds, and all buckets at the root of a remote).

- `F5` or `F3` copies or shows that last version, dated when it was stored.
- `Alt+Enter` on it tells when it was deleted and its last version, proposes
  that version's time for `Go to folder`, and `File versions` lists all its
  versions.
- One `rclone lsjson --s3-versions` of the folder (two on S3, for the
  deletion markers) and one of everything below it, kept like any listing.
  Only where `File versions` is offered.

### Lists as CSV Files

Three folders hold a list the plugin makes, for a spreadsheet, a script or
the quick view (`Ctrl+Q`) of a lister plugin that shows CSV:

| File | In | One line per |
|---|---|---|
| `versions.csv` | a folder of `<remote> [versions]` | version of every file in the folder that has earlier ones, the newest first: `latest`, `earlier` or `deleted` (when it was deleted) |
| `deleted.csv` | a folder of `<remote> [deleted]` | file deleted from the folder, with when it was deleted (S3) and when its last version was stored |
| `remotes.csv` | a configuration's folder | remote: its type, the remote it leads to (`alias`, `crypt`...), the type it is stored on in the end, and the provider |

- The first two cover the folder itself, not those below it, and are listed
  only where the folder holds such files. All have the
  columns `path` (as rclone writes it, `remote:folder/file`) and `rclone
  command`, the same as at the bottom of the [properties](#properties-altenter);
  `version at` is the time for `--s3-version-at`. Times are local, sizes bytes.
- They are made with rclone each time they are viewed or copied, so they show
  the size 0 until then. `remotes.csv` takes one `rclone config redacted` and
  connects to no remote; of the settings it holds only the columns above,
  never a key or a password.
- They are UTF-8 with a byte-order mark and separated by the *list separator*
  of the Windows regional settings, as Excel expects; `CsvSeparator=` under
  `[Settings]` sets `,`, `;`, `|` or `tab`.
- Names come from whoever stored the files: where one could start a formula in
  a spreadsheet, an apostrophe is put before the character. A command that
  would be changed by that, or that a shell could misread, is left out.
- A file of that name on the remote takes precedence; the list is then not
  shown in that folder.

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
fails.

A `gpg-agent` that `gpg` starts on its own keeps running after rclone has
ended, even after Total Commander has, and remembers the passphrase as long
as GnuPG is set to (10 minutes after the last use by default). The plugin's
**Forget** entry and **Disconnect** do not reach it; `gpgconf --kill
gpg-agent` makes it forget. If you press `ESC` or a timeout strikes while
rclone runs, an agent started by that very run ends with it. To avoid that,
start the agent beforehand (Kleopatra, or `gpg-connect-agent /bye`).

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
;CsvSeparator=;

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
  `VersionAt=<remotes>` (patterns, `yes` or `no`) names the remotes
  `Alt+Enter` offers to show [as of an earlier time](#earlier-versions-altenter);
  without it, those of type `s3` and `b2` and `alias` and `crypt`
  remotes over one.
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
- **`ConnectionLog`**: `no` keeps the [connection toolbar](#connection-log)
  away.
- **`CsvSeparator`**: `,`, `;`, `|` or `tab` for the
  [CSV files](#lists-as-csv-files); without it, the one Windows is set to.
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
- S3 and similar storage can hold a file `a.txt` and also files below
  `a.txt/`; the folder then lists the name twice, as a file and as a folder.
  Viewing and copying take the file, entering takes the folder. The file's
  versions are then reached by `File versions` (`Alt+Enter`), which goes to
  `<remote> [versions]\...\a.txt\`; those of the files in the folder by the
  same button on each of them. Windows cannot hold both names in one folder,
  so copying both to one place fails for the second.
- Copying refuses a target path with a name Windows stores differently
  (`a:b`, `CON`, `name.`, `name `) or with a bidi override, also in the
  folders Total Commander creates for a copied folder.
- At most 8 typed passwords (of different configuration files) are
  remembered at once; the oldest is forgotten first, and the connection log
  says so.
- A listing (or **Size**) that takes longer than 30 minutes is stopped, and so
  is a copy that receives nothing for 30 minutes.
- `TCRcloneBrowser.ini` is read up to 4 MiB; a larger file, or one holding
  a NUL character, is ignored.

## Security Notes

- Everything rclone prints - file names included - comes from the remote
  and is treated as untrusted: the JSON reader is strict, names that are not
  valid UTF-8 or contain path separators are left out of listings, a name
  Windows would read differently (`a:b`, `CON`, `name.`) is never written
  to disk, and controls, bidi and invisible characters in the details of
  `Alt+Enter` show as `?`.
- The plugin copies a path only after rclone confirmed it is a file:
  `rclone cat` of a folder would write all the files below it into one.
- Every rclone command the plugin runs only reads: `version`,
  `listremotes`, `lsjson` (with `--stat`, `--metadata`, `--hash`, `-R`, a
  filter for a single folder, and the S3/B2 options that list versions or show
  a time), `cat`, `size`, `about`, `backend features` (what an alias leads
  to), `config redacted` (the settings with the secrets masked, of which only
  the type, the provider or vendor and the remote an alias or `crypt` leads to
  are used) and `backend versioning` with nothing after the bucket. Each
  command line is built from fixed text in one place (`rclone_cli.c`); the
  settings only switch a fixed list of options and never add one of their own.
- rclone runs hidden, in a job object that ends it and everything it started
  when the plugin stops it or Total Commander exits; what it leaves running
  when it ends by itself is ended too, except with a `PasswordCommand`
  (`gpg-agent` is meant to stay). It runs with only its pipes inherited, in
  its own folder rather than in Total Commander's current one.
- Remotes are never changed, but rclone itself may update your local
  `rclone.conf` while reading, as it does when run on its own: a refreshed
  OAuth token (Google Drive, OneDrive, Dropbox...) is saved there,
  encrypted again when the file is encrypted.
- What the plugin cannot protect: rclone itself, and the password command
  you name, run with your rights; the remotes' tokens are as safe as your
  `rclone.conf` (encrypt it). A secret written into `PasswordCommand`
  itself would appear in the log, which records the command.

## External Dependencies

- **Windows** - the plugin imports only `KERNEL32.dll`, `USER32.dll` (the
  properties dialog, the clipboard and moving the panel) and `CRYPT32.dll`
  (for `CryptProtectMemory`), and links the C runtime statically, so no Visual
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
