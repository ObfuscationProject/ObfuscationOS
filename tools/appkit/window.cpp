#include <appkit/appkit.h>
#include <stdio.h>

struct Label
{
    const char* english;
    const char* chinese;

    const char* text() const
    {
        return gui_text(english, chinese);
    }
};

int main(int argc, char** argv)
{
    constexpr Label title{"Greeting", "问候"};
    constexpr Label greeting{"Hello, world!", "你好，世界！"};
    if (argc == 2 && !strcmp(argv[1], "--test"))
    {
        return puts(greeting.text()) < 0 || !*greeting.text();
    }
    return appkit_show("org.example.APP_NAME", title.text(), greeting.text());
}
