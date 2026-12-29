#include "system_users.h"

#include <string.h>

int ok_account_name_available(const char* name)
{
    return strcmp(name, "display") && strcmp(name, "greeter") && strcmp(name, "audio");
}
