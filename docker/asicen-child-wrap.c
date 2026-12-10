/*
 * asicen-child-wrap -- wrapper for the denpa-agent's denpa-asicen child.
 *
 * denpa-agent >= 2.63.0 invokes its bundled denpa-asicen child without
 * --instance, but the asicen-userland argument parser bundled in the
 * child requires --instance whenever --device is given, so every
 * ASICEN enclosure fails to open with
 *   argument error: --device requires --instance
 * (the instance value itself is never read inside the child).
 *
 * This wrapper restores the 2.61.0 behaviour: for calls that carry
 * --device but no --instance, it appends
 *   --instance <enclosure-id>
 * where the enclosure id is derived from the --device value (first
 * port, trailing ".<number>" stripped: "usb:1-2.1.1,1-2.1.2" ->
 * "1-2.1").  All other calls (--version, --list-json, anything
 * without --device, anything already carrying --instance) are passed
 * through untouched.
 *
 * The real child is /opt/asicen-userland/denpa-asicen; the path can be
 * overridden with ASICEN_REAL_CHILD (used by the unit tests).
 *
 * Verification tool for the PX-W3U2 / agent >= 2.63.0 issue, 2026-12-10.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const char *real_child(void)
{
    const char *p = getenv("ASICEN_REAL_CHILD");
    if (p && *p)
        return p;
    return "/opt/asicen-userland/denpa-asicen";
}

static int is_digits(const char *s)
{
    if (!*s)
        return 0;
    for (; *s; s++)
        if (*s < '0' || *s > '9')
            return 0;
    return 1;
}

/* Derive the enclosure id from a --device value.  Returns a malloc'd
 * string, or NULL on allocation failure. */
static char *derive_instance(const char *value)
{
    const char *p = value;
    const char *comma;
    const char *dot;
    size_t len;
    char *id;

    if (strncmp(p, "usb:", 4) == 0)
        p += 4;
    comma = strchr(p, ',');
    len = comma ? (size_t)(comma - p) : strlen(p);
    id = malloc(len + 1);
    if (!id)
        return NULL;
    memcpy(id, p, len);
    id[len] = '\0';
    dot = strrchr(id, '.');
    if (dot && dot != id && is_digits(dot + 1))
        id[dot - id] = '\0';
    return id;
}

int main(int argc, char **argv)
{
    const char *real = real_child();
    const char *device = NULL;
    int have_instance = 0;
    int passthrough = 0;
    int i;

    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "--version") == 0 || strcmp(a, "--list-json") == 0)
            passthrough = 1;
        else if (strcmp(a, "--device") == 0 && i + 1 < argc)
            device = argv[++i];
        else if (strncmp(a, "--device=", 9) == 0)
            device = a + 9;
        else if (strcmp(a, "--instance") == 0 ||
                 strncmp(a, "--instance=", 11) == 0)
            have_instance = 1;
    }

    if (!passthrough && device && !have_instance) {
        char *instance = derive_instance(device);
        if (instance && *instance) {
            char **nargv = malloc(sizeof(char *) * (argc + 3));
            if (nargv) {
                int n = 0;
                for (i = 0; i < argc; i++)
                    nargv[n++] = argv[i];
                nargv[n++] = (char *)"--instance";
                nargv[n++] = instance;
                nargv[n] = NULL;
                fprintf(stderr,
                        "asicen-child-wrap: appending --instance %s\n",
                        instance);
                execv(real, nargv);
                perror("asicen-child-wrap: execv");
                return 127;
            }
        }
        if (instance)
            free(instance);
    }

    execv(real, argv);
    perror("asicen-child-wrap: execv");
    return 127;
}
