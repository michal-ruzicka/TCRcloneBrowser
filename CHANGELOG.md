# Changelog

All notable changes to this project will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased] - 1.0.0-devel

### Added

- **First version.** A read-only Total Commander File System plugin (WFX)
  that browses the remotes of rclone configuration files and copies files
  from them with `F5`, `F3` and `Ctrl+Q`, built on the structure, build,
  hardening and password handling of
  [TCResticBrowser](https://github.com/michal-ruzicka/TCResticBrowser).
- **No rclone server.** Every listing and copy runs its own `rclone lsjson`,
  `lsjson --stat`, `listremotes --json` or `cat` process; nothing listens on
  a network port.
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
- **Google Drive settings** per alias: `DriveSkipGdocs`,
  `DriveSkipShortcuts`, `DriveSharedWithMe`, `DriveTrashedOnly`,
  `DriveExportFormats`. The INI only switches a fixed list of options; it
  never passes options of its own to rclone.
- **Listing cache:** a folder entered again within `ListingCacheSeconds`
  (5 minutes) is shown from memory; `Ctrl+R` reads it anew.
- **Optional diagnostic log** (`[Logging] LogPath`), off by default, without
  passwords.
- Requires **rclone 1.75.1** or newer, the version it is tested with.
