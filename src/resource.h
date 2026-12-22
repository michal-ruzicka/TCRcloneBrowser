/*
 * Resource IDs shared by TCRcloneBrowser.rc and the plugin code
 */
#ifndef RCLONE_WFX_RESOURCE_H /* Not #pragma once: rc.exe reads this file too */
#define RCLONE_WFX_RESOURCE_H

/* The dialog that shows a remote as of an earlier time (Alt+Enter inside a remote) */
#define IDD_AS_OF       100
#define IDC_AS_OF_PATH  1001 /* Read-only edit field: the folder's full path */
#define IDC_AS_OF_COPY  1002 /* "Copy to clipboard": copies the path, then closes */
#define IDC_AS_OF_GO    1003 /* "Go to folder": closes, then Total Commander's panel goes there */
#define IDC_AS_OF_TIME  1004 /* Edit field: the date and time (local without a zone); empty: as it is now */
#define IDC_AS_OF_WHAT  1005 /* What is shown: "<remote>:<path>" */
#define IDC_AS_OF_NOTE  1006 /* Whether the remote keeps earlier versions */
#define IDC_AS_OF_VERSIONS 1007 /* "File versions": the folder of a file's versions */

#endif
