/* extract.c -- the `extract` verb. The walk itself is tree.c; this is the whole-archive
 * granularity of it. Read-only for every dialect, SC1 included. */
#include "dare.h"

int dare_extract(const char *maps_path, const char *out_dir, const char *uax_dir)
{
    DareTree *t=dare_tree_open(maps_path,uax_dir);
    if(!t) return 1;
    int rc=dare_tree_write(t,0,out_dir);
    dare_tree_close(t);
    return rc;
}
