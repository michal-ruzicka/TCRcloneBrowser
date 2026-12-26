/*
 * Resource IDs shared by TCRcloneBrowser.rc and the plugin code
 */
#ifndef RCLONE_WFX_RESOURCE_H /* Not #pragma once: rc.exe reads this file too */
#define RCLONE_WFX_RESOURCE_H

/* The properties of a folder or file, and the remote as of an earlier time (Alt+Enter inside a remote) */
#define IDD_AS_OF       100
#define IDC_AS_OF_PATH  1001 /* Read-only edit field: the folder's full path */
#define IDC_AS_OF_COPY  1002 /* "Copy path": copies the path, then closes */
#define IDC_AS_OF_GO    1003 /* "Go to folder": closes, then Total Commander's panel goes there */
#define IDC_AS_OF_TIME  1004 /* Edit field: the date and time (local without a zone); empty: as it is now */
#define IDC_AS_OF_WHAT  1005 /* What is shown: "<remote>:<path>" */
#define IDC_AS_OF_NOTE  1006 /* Whether the remote keeps earlier versions */
#define IDC_AS_OF_VERSIONS 1007 /* "File versions": the folder of a file's versions */
#define IDC_PROPS_DETAILS  1008 /* Read-only edit field: the details of the folder or file */
#define IDC_PROPS_SIZE     1009 /* "Size": rclone size of the folder (then "Stop") */
#define IDC_PROPS_SPACE    1010 /* "Space": rclone about of the remote (then "Stop") */
#define IDC_PROPS_COMMAND  1012 /* Read-only edit field: the rclone command line listing the path */
#define IDC_PROPS_COPY_COMMAND 1013 /* "Copy command": copies it, then closes */
#define IDC_PROPS_DELETED  1011 /* "Deleted files": the folder's files deleted ("<remote> [deleted]") */

#endif
