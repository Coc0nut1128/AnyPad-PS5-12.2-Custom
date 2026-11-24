#ifndef SCE_DYNAMIC_H
#define SCE_DYNAMIC_H

#include <dlfcn.h>

// 提前声明所有要用到的函数指针
extern int (*p_scePadInit)(void);
extern int (*p_sceUserServiceInitialize)(void *);
extern int (*p_sceUserServiceGetForegroundUser)(int *);
extern int (*p_sceUserServiceGetInitialUser)(int *);
extern int (*p_scePadSetProcessPrivilege)(unsigned int);
extern int (*p_scePadVirtualDeviceInsertData)(int, const void *);
extern int (*p_scePadVirtualDeviceAddDevice)(void *, int);
extern int (*p_scePadOpen)(int, int, int, void *);
extern int (*p_scePadClose)(int);
extern int (*p_scePadReadState)(int, void *);
extern int (*p_scePadGetHandle)(int, int, int);
extern int (*p_sceAppInstUtilInitialize)(void);
extern int (*p_sceAppInstUtilTerminate)(void);
extern int (*p_sceUserServiceGetLoginUserIdList)(int list[4]);
extern int (*p_sceAppInstUtilAppInstallTitleDir)(const char*, const char*, void*);
extern int (*p_sceAppInstUtilAppUnInstall)(const char*);
extern int (*p_sceSystemServiceLaunchWebBrowser)(const char*, void*);
extern int (*p_scePadVirtualDeviceDeleteDevice)(int);
extern int (*p_scePadVirtualDeviceGetRemoteSetting)(int, void *);

// 关键的宏替换（编译时生效）
#define scePadVirtualDeviceGetRemoteSetting p_scePadVirtualDeviceGetRemoteSetting
#define sceUserServiceGetLoginUserIdList p_sceUserServiceGetLoginUserIdList
#define scePadInit p_scePadInit
#define sceUserServiceInitialize p_sceUserServiceInitialize
#define sceUserServiceGetForegroundUser p_sceUserServiceGetForegroundUser
#define sceUserServiceGetInitialUser p_sceUserServiceGetInitialUser
#define scePadSetProcessPrivilege p_scePadSetProcessPrivilege
#define scePadVirtualDeviceAddDevice p_scePadVirtualDeviceAddDevice
#define scePadVirtualDeviceInsertData p_scePadVirtualDeviceInsertData
#define scePadVirtualDeviceDeleteDevice p_scePadVirtualDeviceDeleteDevice
#define scePadOpen p_scePadOpen
#define scePadClose p_scePadClose
#define scePadReadState p_scePadReadState
#define scePadGetHandle p_scePadGetHandle
#define sceAppInstUtilInitialize p_sceAppInstUtilInitialize
#define sceAppInstUtilTerminate p_sceAppInstUtilTerminate
#define sceAppInstUtilAppInstallTitleDir p_sceAppInstUtilAppInstallTitleDir
#define sceAppInstUtilAppUnInstall p_sceAppInstUtilAppUnInstall
#define sceSystemServiceLaunchWebBrowser p_sceSystemServiceLaunchWebBrowser

#endif