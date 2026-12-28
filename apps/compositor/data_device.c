/*
 * wl_data_device_manager (version 3): the clipboard selection.
 *
 * All state of one clipboard is a struct comp_selection (compositor.h): the
 * current source, the devices of the clients that may use it, the client it
 * is offered to and the input serials that may set it. Each
 * session owns one (comp_session.selection), so sessions never share a
 * clipboard; selection_of() is the only place that chooses it for a client.
 *
 * - wl_data_device.set_selection needs the serial of an input event (key,
 *   button or enter) this compositor sent to that client, not older than the
 *   one that set the current selection. Anything else is refused: the source
 *   gets `cancelled` and the selection stays.
 * - The selection is offered to the client with the keyboard focus only:
 *   just before wl_keyboard.enter, when it changes while the client has the
 *   focus, and when the focused client creates its data device. An offer is
 *   dead once the source is replaced or destroyed, or the client loses the
 *   focus (the protocol's rule): receiving from it gives end of file.
 * - The data never passes through the compositor. wl_data_offer.receive
 *   hands the client's descriptor to the source with wl_data_source.send and
 *   closes the compositor's copy, so a source that stalls or dies delays
 *   only the client that waits for it, which needs its own deadline.
 * - comp_selection_withhold() hides the selection (a locked session): the
 *   focused client sees none, no offer is made and existing offers are dead.
 * - Drag and drop is refused: start_drag cancels its source at once, which a
 *   client handles as an aborted drag.
 *
 * Markers (docs/COMPOSITOR.md): OK_COMPOSITOR selection=set|cleared|refused|
 * offered|receive|withheld|available.
 */
#define _GNU_SOURCE
#include "compositor.h"

#include <sys/types.h>
#include <unistd.h>

#include <stdlib.h>
#include <string.h>

#define ALL_ACTIONS                                                                                                    \
    (WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY | WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE                                   \
     | WL_DATA_DEVICE_MANAGER_DND_ACTION_ASK)

struct comp_data_source
{
    struct wl_resource* resource;
    struct comp_selection* selection; /* the clipboard it is or was set on, or NULL */
    struct wl_list offers;            /* comp_data_offer.link */
    char* types[COMP_SELECTION_TYPES];
    int type_count;
    int used;        /* passed to set_selection or start_drag */
    int actions_set; /* set_actions: a drag-and-drop source */
};

struct comp_data_offer
{
    struct wl_resource* resource;
    struct comp_data_source* source; /* NULL once the offer is dead */
    struct wl_list link;
};

static struct comp_selection* selection_of(struct comp_server* server, struct wl_client* client)
{
    (void)server;
    return &comp_session_of(client)->selection;
}

static pid_t pid_of(struct wl_client* client)
{
    pid_t pid = 0;
    if (client)
    {
        wl_client_get_credentials(client, &pid, NULL, NULL);
    }
    return pid;
}

/* wl_data_offer */

static void offer_kill(struct comp_data_offer* offer)
{
    if (!offer->source)
    {
        return;
    }
    offer->source = NULL;
    wl_list_remove(&offer->link);
    wl_list_init(&offer->link);
}

static void offer_resource_destroyed(struct wl_resource* resource)
{
    struct comp_data_offer* offer = wl_resource_get_user_data(resource);
    offer_kill(offer);
    free(offer);
}

static void offer_accept(struct wl_client* client, struct wl_resource* resource, uint32_t serial, const char* type)
{
    /* Drag-and-drop feedback; a selection offer has no use for it. */
    (void)client, (void)resource, (void)serial, (void)type;
}

static int source_has(const struct comp_data_source* source, const char* type)
{
    for (int index = 0; index < source->type_count; ++index)
    {
        if (!strcmp(source->types[index], type))
        {
            return 1;
        }
    }
    return 0;
}

static void offer_receive(struct wl_client* client, struct wl_resource* resource, const char* type, int fd)
{
    struct comp_data_offer* offer = wl_resource_get_user_data(resource);
    struct comp_data_source* source = offer->source;
    const char* result = "sent";
    if (!source)
    {
        result = "dead-offer";
    }
    else if (!source_has(source, type))
    {
        result = "type-not-offered";
    }
    else
    {
#ifdef OK_WAYLAND_BRIDGE
        if (!source->resource)
        {
            bridge_receive(client, type, fd);
            return;
        }
#endif
        wl_data_source_send_send(source->resource, type, fd);
    }
    /* A receive that is not passed on ends with the closed descriptor. */
    close(fd);
    comp_log("OK_COMPOSITOR selection=receive pid=%d result=%s\n", (int)pid_of(client), result);
}

static void offer_destroy(struct wl_client* client, struct wl_resource* resource)
{
    (void)client;
    wl_resource_destroy(resource);
}

static void offer_finish(struct wl_client* client, struct wl_resource* resource)
{
    (void)client;
    wl_resource_post_error(resource, WL_DATA_OFFER_ERROR_INVALID_FINISH, "not a drag-and-drop offer");
}

static void offer_set_actions(
    struct wl_client* client,
    struct wl_resource* resource,
    uint32_t actions,
    uint32_t preferred
)
{
    (void)client, (void)actions, (void)preferred;
    wl_resource_post_error(resource, WL_DATA_OFFER_ERROR_INVALID_OFFER, "not a drag-and-drop offer");
}

static const struct wl_data_offer_interface offer_implementation = {
    .accept = offer_accept,
    .receive = offer_receive,
    .destroy = offer_destroy,
    .finish = offer_finish,
    .set_actions = offer_set_actions,
};

/* The selection's current state to one device: a new offer, or none. */
static void send_selection(struct comp_selection* selection, struct wl_resource* device)
{
    struct comp_data_source* source = selection->withheld ? NULL : selection->source;
    if (!source)
    {
        wl_data_device_send_selection(device, NULL);
        return;
    }
    struct wl_client* client = wl_resource_get_client(device);
    struct comp_data_offer* offer = calloc(1, sizeof(*offer));
    if (offer)
    {
        offer->resource = wl_resource_create(client, &wl_data_offer_interface, wl_resource_get_version(device), 0);
    }
    if (!offer || !offer->resource)
    {
        free(offer);
        wl_client_post_no_memory(client);
        return;
    }
    offer->source = source;
    wl_list_insert(&source->offers, &offer->link);
    wl_resource_set_implementation(offer->resource, &offer_implementation, offer, offer_resource_destroyed);
    wl_data_device_send_data_offer(device, offer->resource);
    for (int index = 0; index < source->type_count; ++index)
    {
        wl_data_offer_send_offer(offer->resource, source->types[index]);
    }
    wl_data_device_send_selection(device, offer->resource);
    comp_log("OK_COMPOSITOR selection=offered pid=%d types=%d\n", (int)pid_of(client), source->type_count);
}

/* Ends every offer of the current source: replaced, withheld or unfocused. */
static void kill_offers(struct comp_selection* selection)
{
    struct comp_data_offer *offer, *next;
    if (!selection->source)
    {
        return;
    }
    wl_list_for_each_safe(offer, next, &selection->source->offers, link) offer_kill(offer);
}

static void offer_to_focus(struct comp_selection* selection)
{
    struct wl_resource* device;
    if (!selection->focus)
    {
        return;
    }
    wl_resource_for_each(device, &selection->devices)
    {
        if (wl_resource_get_client(device) == selection->focus)
        {
            send_selection(selection, device);
        }
    }
}

static void replace_source(struct comp_selection* selection, struct comp_data_source* source)
{
    struct comp_data_source* previous = selection->source;
    if (previous)
    {
        kill_offers(selection);
        previous->selection = NULL;
        wl_data_source_send_cancelled(previous->resource);
    }
    selection->source = source;
    if (source)
    {
        source->selection = selection;
    }
    offer_to_focus(selection);
}

#ifdef OK_WAYLAND_BRIDGE
/* The service owns this item. Reuse the ordinary offer lifetime. */
void comp_selection_native(struct comp_selection* selection, const char* type)
{
    kill_offers(selection);
    struct comp_data_source* source = selection->source;
    if (source)
    {
        free(source->types[0]);
        free(source);
        selection->source = NULL;
    }
    if (type)
    {
        source = calloc(1, sizeof(*source));
        if (!source || !(source->types[0] = strdup(type)))
        {
            free(source);
            wl_client_post_no_memory(selection->focus);
            return;
        }
        source->type_count = 1;
        wl_list_init(&source->offers);
        selection->source = source;
    }
    offer_to_focus(selection);
}
#endif

/* wl_data_source */

static void source_resource_destroyed(struct wl_resource* resource)
{
    struct comp_data_source* source = wl_resource_get_user_data(resource);
    struct comp_selection* selection = source->selection;
    struct comp_data_offer *offer, *next;
    wl_list_for_each_safe(offer, next, &source->offers, link) offer_kill(offer);
    if (selection && selection->source == source)
    {
        /* The owner destroyed it, disconnected or died. */
        selection->source = NULL;
        comp_log("OK_COMPOSITOR selection=cleared reason=source-gone\n");
        offer_to_focus(selection);
    }
    for (int index = 0; index < source->type_count; ++index)
    {
        free(source->types[index]);
    }
    free(source);
}

static void source_offer(struct wl_client* client, struct wl_resource* resource, const char* type)
{
    struct comp_data_source* source = wl_resource_get_user_data(resource);
    if (source_has(source, type))
    {
        return;
    }
    if (source->type_count == COMP_SELECTION_TYPES || strlen(type) > COMP_SELECTION_TYPE_LENGTH)
    {
        wl_client_post_implementation_error(client, "too many or too long data source types");
        return;
    }
    char* copy = strdup(type);
    if (!copy)
    {
        wl_client_post_no_memory(client);
        return;
    }
    source->types[source->type_count++] = copy;
}

static void source_destroy(struct wl_client* client, struct wl_resource* resource)
{
    (void)client;
    wl_resource_destroy(resource);
}

static void source_set_actions(struct wl_client* client, struct wl_resource* resource, uint32_t actions)
{
    (void)client;
    struct comp_data_source* source = wl_resource_get_user_data(resource);
    if (actions & ~(uint32_t)ALL_ACTIONS)
    {
        wl_resource_post_error(resource, WL_DATA_SOURCE_ERROR_INVALID_ACTION_MASK, "invalid action mask 0x%x", actions);
    }
    else if (source->actions_set || source->used)
    {
        wl_resource_post_error(
            resource,
            WL_DATA_SOURCE_ERROR_INVALID_SOURCE,
            "set_actions once, before the source is used"
        );
    }
    source->actions_set = 1;
}

static const struct wl_data_source_interface source_implementation = {
    .offer = source_offer,
    .destroy = source_destroy,
    .set_actions = source_set_actions,
};

/* wl_data_device */

static int claim_source(struct wl_resource* device, struct comp_data_source* source)
{
    if (source->used)
    {
        wl_resource_post_error(device, WL_DATA_DEVICE_ERROR_USED_SOURCE, "the source has already been used");
        return -1;
    }
    source->used = 1;
    return 0;
}

static void device_start_drag(
    struct wl_client* client,
    struct wl_resource* resource,
    struct wl_resource* source_resource,
    struct wl_resource* origin,
    struct wl_resource* icon,
    uint32_t serial
)
{
    (void)origin, (void)icon, (void)serial;
    if (source_resource)
    {
        if (claim_source(resource, wl_resource_get_user_data(source_resource)))
        {
            return;
        }
        wl_data_source_send_cancelled(source_resource);
    }
    comp_log("OK_COMPOSITOR drag=refused pid=%d\n", (int)pid_of(client));
}

static int serial_allowed(const struct comp_selection* selection, const struct wl_client* client, uint32_t serial)
{
    if (selection->serial_valid && (int32_t)(serial - selection->serial) < 0)
    {
        return 0; /* older than the event that set the current selection */
    }
    for (int index = 0; index < COMP_SELECTION_SERIALS; ++index)
    {
        if (selection->serials[index].client == client && selection->serials[index].serial == serial)
        {
            return 1;
        }
    }
    return 0;
}

static void device_set_selection(
    struct wl_client* client,
    struct wl_resource* resource,
    struct wl_resource* source_resource,
    uint32_t serial
)
{
    struct comp_selection* selection = wl_resource_get_user_data(resource);
    struct comp_data_source* source = source_resource ? wl_resource_get_user_data(source_resource) : NULL;
    if (source)
    {
        if (claim_source(resource, source))
        {
            return;
        }
        if (source->actions_set)
        {
            wl_resource_post_error(
                source_resource,
                WL_DATA_SOURCE_ERROR_INVALID_SOURCE,
                "a drag-and-drop source cannot be the selection"
            );
            return;
        }
    }
    if (!selection || selection->withheld || !serial_allowed(selection, client, serial))
    {
        if (source)
        {
            wl_data_source_send_cancelled(source_resource);
        }
        comp_log(
            "OK_COMPOSITOR selection=refused pid=%d reason=%s\n",
            (int)pid_of(client),
            !selection || selection->withheld ? "withheld" : "serial"
        );
        return;
    }
#ifdef OK_WAYLAND_BRIDGE
    bridge_select(client, serial, source_resource, source ? source->types : NULL, source ? source->type_count : 0);
    return;
#endif
    selection->serial = serial;
    selection->serial_valid = 1;
    if (source)
    {
        comp_log("OK_COMPOSITOR selection=set pid=%d types=%d\n", (int)pid_of(client), source->type_count);
    }
    else
    {
        comp_log("OK_COMPOSITOR selection=cleared reason=request pid=%d\n", (int)pid_of(client));
    }
    replace_source(selection, source);
}

static void device_release(struct wl_client* client, struct wl_resource* resource)
{
    (void)client;
    wl_resource_destroy(resource);
}

static const struct wl_data_device_interface device_implementation = {
    .start_drag = device_start_drag,
    .set_selection = device_set_selection,
    .release = device_release,
};

static void device_resource_destroyed(struct wl_resource* resource)
{
    wl_list_remove(wl_resource_get_link(resource));
}

/* wl_data_device_manager */

static void manager_create_source(struct wl_client* client, struct wl_resource* resource, uint32_t id)
{
    struct comp_data_source* source = calloc(1, sizeof(*source));
    if (source)
    {
        source->resource = wl_resource_create(client, &wl_data_source_interface, wl_resource_get_version(resource), id);
    }
    if (!source || !source->resource)
    {
        free(source);
        wl_client_post_no_memory(client);
        return;
    }
    wl_list_init(&source->offers);
    wl_resource_set_implementation(source->resource, &source_implementation, source, source_resource_destroyed);
}

static void manager_get_device(
    struct wl_client* client,
    struct wl_resource* resource,
    uint32_t id,
    struct wl_resource* seat
)
{
    (void)seat; /* one seat */
    struct comp_selection* selection = selection_of(wl_resource_get_user_data(resource), client);
    struct wl_resource* device =
        wl_resource_create(client, &wl_data_device_interface, wl_resource_get_version(resource), id);
    if (!device)
    {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(device, &device_implementation, selection, device_resource_destroyed);
    wl_list_insert(&selection->devices, wl_resource_get_link(device));
    if (selection->focus == client)
    {
        send_selection(selection, device);
    }
}

static const struct wl_data_device_manager_interface manager_implementation = {
    .create_data_source = manager_create_source,
    .get_data_device = manager_get_device,
};

static void bind_manager(struct wl_client* client, void* data, uint32_t version, uint32_t id)
{
    struct wl_resource* resource = wl_resource_create(client, &wl_data_device_manager_interface, (int)version, id);
    if (!resource)
    {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(resource, &manager_implementation, data, NULL);
}

int comp_data_device_init(struct comp_server* server)
{
    return wl_global_create(server->display, &wl_data_device_manager_interface, 3, server, bind_manager) ? 0 : -1;
}

/* The state */

void comp_selection_init(struct comp_selection* selection)
{
    memset(selection, 0, sizeof(*selection));
    wl_list_init(&selection->devices);
}

void comp_selection_fini(struct comp_selection* selection)
{
    /* Clients may outlive the clipboard (a session that ends): their
     * devices and source stay valid objects without a clipboard. */
    struct wl_resource *device, *next;
    selection->focus = NULL;
    if (selection->source)
    {
        kill_offers(selection);
        selection->source->selection = NULL;
        selection->source = NULL;
    }
    wl_resource_for_each_safe(device, next, &selection->devices)
    {
        wl_resource_set_user_data(device, NULL);
        wl_list_remove(wl_resource_get_link(device));
        wl_list_init(wl_resource_get_link(device));
    }
}

void comp_selection_input_serial(struct comp_selection* selection, struct wl_client* client, uint32_t serial)
{
    selection->serials[selection->next_serial].client = client;
    selection->serials[selection->next_serial].serial = serial;
    selection->next_serial = (selection->next_serial + 1) % COMP_SELECTION_SERIALS;
}

void comp_selection_focus(struct comp_selection* selection, struct wl_client* client)
{
    if (selection->focus == client)
    {
        return;
    }
#ifdef OK_WAYLAND_BRIDGE
    struct wl_client* peer = client ? client : selection->focus;
    selection->focus = client;
    bridge_clipboard_focus(peer, client != NULL);
    return;
#endif
    kill_offers(selection);
    selection->focus = client;
    offer_to_focus(selection);
}

void comp_selection_withhold(struct comp_selection* selection, int withheld)
{
    if (selection->withheld == withheld)
    {
        return;
    }
    selection->withheld = withheld;
    comp_log("OK_COMPOSITOR selection=%s\n", withheld ? "withheld" : "available");
    if (withheld)
    {
        kill_offers(selection);
    }
    offer_to_focus(selection);
}
