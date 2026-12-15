# Change Log

## v1.12.1 - 2026/12/15
- `cleanBytes()` refactoring, bug fixes, removed orphaned definition.
- more precise empty file error print.
- winbuild.bat stops on invalid param, added basic param has value check
- `getSize()` refactoring
- `fseek` refactoring to `my_fseek` with 64-bit offsets
- improved error checking and reporting.

## v1.12.0 - 2026/12/12
- in `ProcessHandlerWin`
    - bug fixes, leaks, protections.
    - memory layout labels stack and TEB regions
    - `listProcessStackTrace` lists a stack trace.
    - heap region labeling
- `Finder_initFailure` checks needle and it's length now. 
  Its callers check its return type and bail out on failure.


## v1.11.6 - 2026/12/11

- in `ProcessHandlerLinux`
    - bug fixes in `ProcessHandlerLinux`, return types, values, initialization and stuff.
    - `makeStartHitAccessableMemory` hits the next valid region now, if start is outside a region or the the region, start is in.
    - `fgets()` calls replaced with `getline()` calls.
    - `parseProcMapsLine` parsing names with spaces now.
    - `/proc/pid/mem` opened once and passed down, instead of opening/closing it multiple times.
      Less open/close calls.
      Save against reused pid, if original process gets closed midway.
    - modules are identified by `dev` and `inode`, instead of `inode` alone, which is not unique.
    - `listRunningProcesses` got a fallback name for none named processes.
    - running processes listed ordered by id.
    - `listProcessThreads` implemented.
    - `writeProcessMemory` checks target before writing for better error handling.
    - `listProcessStackTrace` stub.
    - process name retrieved from exe or comm, instead of cmd line.
    - heap area listing using glibc heap_info header.
- removed unused unicode funcitions in `Printer`.
- c language standard set to c17.
- UTF8ToUTF16LE inlen calculation fix



## v1.11.5 - 2026/09/03

- realpath_noent for linux path expanding of non existing pathes.



## v1.11.4 - 2026/08/12

- -ci case insensitive search now also works for -fu (utf-16le) in the ascii range



## v1.11.3 - 2026/08/11

- fixed /ci bug for /fu, which wrongly partly was applied to /fu searches too
- added change log
- refactoring



## v1.11.2 - 2026/08/07

- -e end parameter to limit file window to an hard end less than file size for printing and searching
- -mfc max find count parameter to limit find mode to a max number of found items
- forced breaking mode for stdin/stdout redirected calls
- some further ongoing refactoring



## v1.10.14 - 2026/07/31

- dropped unicode printing for complexity and security reasons



## v1.10.2 - 2026/07/28

- linux process int size fix



## v1.10.1 - 2026/07/24 

- column layout options
- hex value/group size options
- explicit offset printing
- search in break mode complies to length settings
- custom col size for some layouts
