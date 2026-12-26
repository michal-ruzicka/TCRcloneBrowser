# Changelog

All notable changes to this project will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [v1.0.0] – 2026-12-26

### Added

- **First version.** A read-only Total Commander File System plugin (WFX)
  that browses the remotes of rclone configuration files and copies files
  from them with `F5`, `F3` and `Ctrl+Q`, built on the structure, build,
  hardening and password handling of
  [TCResticBrowser](https://github.com/michal-ruzicka/TCResticBrowser).
- **No rclone server.** Everything runs its own `rclone` process (`lsjson`,
  `listremotes`, `cat` and a few more that only read); nothing listens on a
  network port.
- **A shortcut to each configuration file**, `<alias>.rclone-config.url`
  beside its folder, to view or open the file from Total Commander.
- **Several configuration files** under aliases (`[Configs]`), or the one
  rclone uses itself when none is set.
- **Encrypted configuration files**: the password is asked for when rclone
  needs it and kept encrypted in locked memory for `PasswordTimeoutSeconds`,
  or left to rclone with `[Config: <alias>] PasswordCommand` (environment
  variables expanded, so `%RCLONE_PASSWORD_COMMAND%` takes over rclone's own).
- **`[Config: <alias>] ServerModTime=s3_*`** lists S3 and Swift folders of
  the remotes named (wildcards, or `yes` for all) without a request per
  file (`--use-server-modtime`), showing upload times; `NoModTime` reads no
  time at all.
- **Fail fast for browsing:** `[Config: <alias>] ConnectTimeoutSeconds` and
  `LowLevelRetries` (`--contimeout`, `--low-level-retries`), so an
  unreachable server does not hold the panel for minutes.
- **S3 and B2 as of an earlier time:** `Alt+Enter` inside a remote opens a
  dialog for a date and time and goes to the folder
  `<remote> [YYYY-MM-DD HH.MM.SS[.mmm] +HHMM]` (to the millisecond, with the
  zone), listed and copied with `--s3-version-at` / `--b2-version-at`. For
  an S3 bucket the dialog says whether it keeps earlier versions (`rclone
  backend versioning`, run only as a fixed, read-only command line).
  `[Config: <alias>] VersionAt` chooses the remotes; by default those of
  type `s3` and `b2`, also behind an `alias` or `crypt` remote, whose names
  and contents come decrypted.
- **The versions of a file:** on a file, the dialog's `File versions` goes
  to `<file>\`, which lists every version of it (`--s3-versions`,
  `--b2-versions`) named by the time it was stored; view or copy one, or
  `Alt+Enter` on it to see its folder as of that moment. On S3 it also
  lists when the file was deleted (`--s3-version-deleted`).
- **Files with earlier versions:** on a folder, a bucket or a remote,
  `File versions` goes to `<remote> [versions]\<folder>`, which lists the files
  that have any, each as a folder of its versions.
- **Deleted files:** the dialog's `Deleted files` goes to
  `<remote> [deleted]\<folder>`, which lists the files deleted from a folder,
  dated when they were deleted, to copy their last version. None of this is
  offered in an S3 bucket that never had versioning.
- **Lists as CSV files:** `versions.csv` and `deleted.csv` in the folders of
  versions and deleted files, and `remotes.csv` in a configuration's folder,
  with rclone paths and commands; `[Settings] CsvSeparator`.
- **Properties:** `Alt+Enter` inside any remote shows the details of a file
  (`lsjson --stat --metadata`, hashes where the remote stores them), the
  size of a folder (`rclone size`) and the space of the remote (`rclone
  about`), the last two on request and stoppable; of a remote its type and
  provider (S3, WebDAV, OneDrive). It also offers the `rclone lsl` command
  line listing the same item, to copy into a terminal.
- **Google Drive settings** per alias: `DriveSkipGdocs`,
  `DriveSkipShortcuts`, `DriveSharedWithMe`, `DriveTrashedOnly`,
  `DriveExportFormats`. The INI only switches a fixed list of options; it
  never passes options of its own to rclone.
- **Listing cache:** a folder entered again within `ListingCacheSeconds`
  (5 minutes) is shown from memory; `Ctrl+R` reads it anew.
- **Optional diagnostic log** (`[Logging] LogPath`), off by default, without
  passwords.
- Requires **rclone 1.75.1** or newer; tested with that version and with the
  latest release of rclone.


[v1.0.0]: https://github.com/michal-ruzicka/TCRcloneBrowser/releases/tag/v1.0.0
