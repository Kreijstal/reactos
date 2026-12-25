#define STANDALONE
#include <apitest.h>

extern void func_attrib(void);
extern void func_attrib_link(void);
extern void func_cacls(void);
extern void func_cd(void);
extern void func_certutil(void);
extern void func_completion(void);
extern void func_copy(void);
extern void func_del(void);
extern void func_echo(void);
extern void func_exit(void);
extern void func_fc(void);
extern void func_net_user(void);
extern void func_pathext(void);
extern void func_pushd(void);
extern void func_quote(void);
extern void func_ren(void);
extern void func_robocopy(void);
extern void func_vol(void);

const struct test winetest_testlist[] =
{
    { "attrib", func_attrib },
    { "attrib_link", func_attrib_link },
    { "cacls", func_cacls },
    { "cd", func_cd },
    { "certutil", func_certutil },
    { "completion", func_completion },
    { "copy", func_copy },
    { "del", func_del },
    { "echo", func_echo },
    { "exit", func_exit },
    { "fc", func_fc },
    { "net_user", func_net_user },
    { "pathext", func_pathext },
    { "pushd", func_pushd },
    { "quote", func_quote },
    { "ren", func_ren },
    { "robocopy", func_robocopy },
    { "vol", func_vol },
    { 0, 0 }
};
