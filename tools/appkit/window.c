#include <appkit/appkit.h>
#include <stdio.h>

int main(int argc, char** argv)
{
    const char* greeting = gui_text("Hello, world!", "你好，世界！");
    if (argc == 2 && !strcmp(argv[1], "--test"))
    {
        return puts(greeting) < 0 || !*greeting;
    }
    if (argc == 2 && !strcmp(argv[1], "--window-test"))
    {
        if (appkit_run_message("org.example.APP_NAME", gui_text("Greeting", "问候"), greeting, 1))
        {
            return 1;
        }
        return puts("Greeting frame presented") < 0;
    }
    return appkit_show("org.example.APP_NAME", gui_text("Greeting", "问候"), greeting);
}
