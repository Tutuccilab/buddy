/* main.c - start of the program.
       buddy [config.json | image folder | img.json] [--scale 1.5] [--screenshot file.ppm]
       buddy --run config.json --step read|segment|spots|reassign|all ...      without the window, see cli.c
   --screenshot: the F12 key writes the window to that file (file_2.ppm, ... for the next ones); used for testing. */
#include <stdio.h>
#include <stdlib.h>
#include "base.h"
int app_main(int argc, char **argv);
int cli_main(int argc, char **argv);            /* cli.c: -1 = no --run on the command line */
static int start(int argc, char **argv) { int code = cli_main(argc, argv); return code >= 0 ? code : app_main(argc, argv); }

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
int main(void) {
    int argc = 0;
    wchar_t **wide = CommandLineToArgvW(GetCommandLineW(), &argc);
    char **argv = calloc((size_t)argc + 1, sizeof(char *));
    for (int i = 0; i < argc; i++) {
        int n = WideCharToMultiByte(CP_UTF8, 0, wide[i], -1, NULL, 0, NULL, NULL);
        argv[i] = malloc((size_t)n + 1);
        WideCharToMultiByte(CP_UTF8, 0, wide[i], -1, argv[i], n, NULL, NULL);
    }
    return start(argc, argv);
}
int WINAPI WinMain(HINSTANCE a, HINSTANCE b, LPSTR c, int d) { (void)a; (void)b; (void)c; (void)d; return main(); }
#else
int main(int argc, char **argv) { return start(argc, argv); }
#endif
