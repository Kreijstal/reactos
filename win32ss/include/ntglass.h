/* Private, pointer-size independent DWM client requests. */
#pragma once

#define HWNDPARAM_ROUTINE_ROS_SETGLASS 0x1006

#define ROS_GLASS_ENABLE      0x01
#define ROS_GLASS_REGION      0x02
#define ROS_GLASS_TRANSITION  0x04
#define ROS_GLASS_FRAME       0x08

typedef struct _ROS_GLASS_INFO
{
    ULONG Flags;
    BOOL Enable;
    ULONG Region;
    BOOL Transition;
    LONG Left, Right, Top, Bottom;
} ROS_GLASS_INFO;
