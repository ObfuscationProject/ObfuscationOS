#ifndef OK_SESSION_APPEARANCE_H
#define OK_SESSION_APPEARANCE_H

/* Three ASCII digits: en/zh, plain/fun, mountains/paper/plain. */
enum
{
    SS_LOOK_SIZE = 4
};

static inline int ss_look_valid(const char* look)
{
    return look && (look[0] == '0' || look[0] == '1') && (look[1] == '0' || look[1] == '1') && look[2] >= '0'
           && look[2] <= '2' && !look[3];
}

#endif
