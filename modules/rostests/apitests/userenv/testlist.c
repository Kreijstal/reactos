
#define STANDALONE
#include <apitest.h>

extern void func_DeleteProfile(void);
extern void func_GetProfileDirs(void);
extern void func_LoadUserProfile(void);
extern void func_ProfileSecurity(void);
extern void func_ShellFolders(void);
extern void func_UnloadUserProfile(void);

const struct test winetest_testlist[] =
{
    { "DeleteProfile", func_DeleteProfile },
    { "GetProfileDirs", func_GetProfileDirs },
    { "LoadUserProfile", func_LoadUserProfile },
    { "ProfileSecurity", func_ProfileSecurity },
    { "ShellFolders", func_ShellFolders },
    { "UnloadUserProfile", func_UnloadUserProfile },
    { 0, 0 }
};
