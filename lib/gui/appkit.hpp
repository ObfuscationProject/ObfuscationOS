#ifndef OK_APPKIT_HPP
#define OK_APPKIT_HPP
#include "appkit.h"

#include <errno.h>

namespace ok
{
class application
{
    ak_app* app_ = nullptr;

public:
    application() = default;
    application(const application&) = delete;
    application& operator=(const application&) = delete;

    ~application()
    {
        ak_destroy(app_);
    }

    int create(const char* id, const char* fonts = nullptr)
    {
        if (app_)
        {
            return EALREADY;
        }
        return ak_create(&app_, id, fonts);
    }

    ak_app* get() const
    {
        return app_;
    }

    int add(
        int kind,
        ak_rect bounds,
        const char* text,
        ak_view*& view,
        ak_action action = nullptr,
        void* user = nullptr
    )
    {
        return ak_add(app_, kind, bounds, text, action, user, &view);
    }

    int run(const char* title, int width, int height)
    {
        return ak_run(app_, title, width, height);
    }
};
} // namespace ok
#endif
