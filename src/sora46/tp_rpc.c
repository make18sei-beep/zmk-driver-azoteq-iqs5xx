/*
 * Sora46: custom Studio RPC subsystem "sora46_tp" for the keymap-web page.
 * Reads and changes gesture bindings and pad settings (see tp_gestures.c).
 *
 * Copyright (c) 2026 Sora46 / make18sei-beep
 * SPDX-License-Identifier: MIT
 */

#include <stdio.h>
#include <string.h>
#include <pb_decode.h>
#include <pb_encode.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zmk/studio/custom.h>
#include <sora46/tp/tp.pb.h>
#include <sora46/tp_store.h>
#include <sora46/user_macro.h>

LOG_MODULE_DECLARE(sora46_tp, CONFIG_ZMK_LOG_LEVEL);

static struct zmk_rpc_custom_subsystem_meta sora46_tp_meta = {
    ZMK_RPC_CUSTOM_SUBSYSTEM_UI_URLS("http://localhost:5174/"),
    .security = ZMK_STUDIO_RPC_HANDLER_SECURED,
};

ZMK_RPC_CUSTOM_SUBSYSTEM(sora46_tp, &sora46_tp_meta, sora46_tp_handle);
ZMK_RPC_CUSTOM_SUBSYSTEM_RESPONSE_BUFFER(sora46_tp, sora46_tp_Response);

static bool store_dirty(void) {
    return sora46_tp_dirty() ||
           (IS_ENABLED(CONFIG_SORA46_USER_MACRO) && sora46_umac_dirty());
}

static void set_error(sora46_tp_Response *resp, const char *msg, int rc) {
    resp->which_response_type = sora46_tp_Response_error_tag;
    snprintf(resp->response_type.error.message, sizeof(resp->response_type.error.message),
             "%s (%d)", msg, rc);
}

static void set_ok(sora46_tp_Response *resp) {
    resp->which_response_type = sora46_tp_Response_ok_tag;
    resp->response_type.ok.dirty = store_dirty();
}

static int get_config(uint8_t pad, sora46_tp_Response *resp) {
    sora46_tp_PadConfig *c = &resp->response_type.config;
    resp->which_response_type = sora46_tp_Response_config_tag;
    c->pad = pad;
    c->present = sora46_tp_pad_present(pad);
    c->dirty = store_dirty();
    if (!c->present) {
        return 0;
    }
    c->connected = sora46_tp_pad_connected(pad);
    strncpy(c->name, sora46_tp_pad_name(pad), sizeof(c->name) - 1);

    c->bindings_count = TPG_COUNT;
    for (uint8_t g = 0; g < TPG_COUNT; g++) {
        struct sora46_tp_rpc_binding b;
        sora46_tp_get_binding(pad, g, &b);
        c->bindings[g] = (sora46_tp_Binding){
            .behavior_id = b.behavior_id, .param1 = b.param1, .param2 = b.param2};
    }

    struct sora46_tp_settings s;
    int rc = sora46_tp_get_pad_settings(pad, &s);
    if (rc < 0) {
        return rc;
    }
    c->settings_count = TPS_COUNT;
    for (int i = 0; i < TPS_COUNT; i++) {
        c->settings[i] = s.v[i];
    }
    return 0;
}

static int get_macro(uint32_t slot, sora46_tp_Response *resp) {
    static struct sora46_umac m; /* requests are handled one at a time */
    int rc = slot < SORA46_UMAC_SLOTS ? sora46_umac_get(slot, &m) : -EINVAL;
    if (rc < 0) {
        return rc;
    }
    sora46_tp_MacroConfig *c = &resp->response_type.macro;
    resp->which_response_type = sora46_tp_Response_macro_tag;
    c->slot = slot;
    c->slots = SORA46_UMAC_SLOTS;
    c->max_steps = SORA46_UMAC_STEPS;
    strncpy(c->name, m.name, sizeof(c->name) - 1);
    c->wait_ms = m.wait_ms;
    c->tap_ms = m.tap_ms;
    c->steps_count = m.count;
    for (int i = 0; i < m.count; i++) {
        c->steps[i] = (sora46_tp_Binding){.behavior_id = m.steps[i].behavior_id,
                                          .param1 = m.steps[i].param1,
                                          .param2 = m.steps[i].param2};
    }
    return 0;
}

#if defined(CONFIG_THREAD_MONITOR) && defined(CONFIG_THREAD_STACK_INFO) &&                         \
    defined(CONFIG_INIT_STACKS)
static void add_thread(const struct k_thread *thread, void *user_data) {
    sora46_tp_Diag *d = user_data;
    if (d->threads_count >= ARRAY_SIZE(d->threads)) {
        return;
    }
    sora46_tp_ThreadStack *t = &d->threads[d->threads_count++];
    size_t unused = 0;
    const char *name = k_thread_name_get((k_tid_t)thread);
    strncpy(t->name, name ? name : "", sizeof(t->name) - 1);
    t->size = thread->stack_info.size;
    k_thread_stack_space_get(thread, &unused);
    t->unused = unused;
}

static int get_diag(sora46_tp_Response *resp) {
    resp->which_response_type = sora46_tp_Response_diag_tag;
    resp->response_type.diag.uptime_s = k_uptime_get() / 1000;
    k_thread_foreach_unlocked(add_thread, &resp->response_type.diag);
    return 0;
}
#else
static int get_diag(sora46_tp_Response *resp) { return -ENOTSUP; }
#endif

static int handle_macro(const sora46_tp_Request *req, sora46_tp_Response *resp) {
    switch (req->which_request_type) {
    case sora46_tp_Request_get_macro_tag:
        return get_macro(req->request_type.get_macro.slot, resp);
    case sora46_tp_Request_set_macro_tag: {
        const sora46_tp_SetMacroRequest *r = &req->request_type.set_macro;
        if (r->slot >= SORA46_UMAC_SLOTS) {
            return -EINVAL;
        }
        return sora46_umac_set(r->slot, r->name, r->wait_ms, r->tap_ms, r->count);
    }
    case sora46_tp_Request_set_macro_step_tag: {
        const sora46_tp_SetMacroStepRequest *r = &req->request_type.set_macro_step;
        if (r->slot >= SORA46_UMAC_SLOTS || !r->has_step || r->step.behavior_id > UINT16_MAX) {
            return -EINVAL;
        }
        struct sora46_umac_step s = {.behavior_id = r->step.behavior_id,
                                     .param1 = r->step.param1,
                                     .param2 = r->step.param2};
        return sora46_umac_set_step(r->slot, r->index, &s);
    }
    }
    return -ENOTSUP;
}

static bool sora46_tp_handle(const zmk_custom_CallRequest *raw, pb_callback_t *encode_response) {
    sora46_tp_Response *resp =
        ZMK_RPC_CUSTOM_SUBSYSTEM_RESPONSE_BUFFER_ALLOCATE(sora46_tp, encode_response);
    sora46_tp_Request req = sora46_tp_Request_init_zero;

    pb_istream_t in = pb_istream_from_buffer(raw->payload.bytes, raw->payload.size);
    if (!pb_decode(&in, sora46_tp_Request_fields, &req)) {
        set_error(resp, "decode", -EINVAL);
        return true;
    }

    int rc = 0;
    switch (req.which_request_type) {
    case sora46_tp_Request_get_config_tag:
        rc = get_config(req.request_type.get_config.pad, resp);
        break;
    case sora46_tp_Request_set_binding_tag: {
        const sora46_tp_SetBindingRequest *r = &req.request_type.set_binding;
        struct sora46_tp_rpc_binding b = {.behavior_id = SORA46_TP_NO_BEHAVIOR};
        if (r->has_binding) {
            b.behavior_id = r->binding.behavior_id;
            b.param1 = r->binding.param1;
            b.param2 = r->binding.param2;
        }
        rc = sora46_tp_set_binding(r->pad, r->gesture, &b);
        break;
    }
    case sora46_tp_Request_set_setting_tag: {
        const sora46_tp_SetSettingRequest *r = &req.request_type.set_setting;
        rc = sora46_tp_set_pad_setting(r->pad, r->id, r->value);
        break;
    }
    case sora46_tp_Request_save_tag:
        rc = sora46_tp_save();
        if (IS_ENABLED(CONFIG_SORA46_USER_MACRO)) {
            int rc2 = sora46_umac_save();
            rc = rc < 0 ? rc : rc2;
        }
        break;
    case sora46_tp_Request_discard_tag:
        rc = sora46_tp_discard();
        if (IS_ENABLED(CONFIG_SORA46_USER_MACRO)) {
            sora46_umac_discard();
        }
        break;
    case sora46_tp_Request_reset_tag:
        rc = sora46_tp_reset(req.request_type.reset.pad);
        break;
    case sora46_tp_Request_get_diag_tag:
        rc = get_diag(resp);
        break;
    default:
        rc = IS_ENABLED(CONFIG_SORA46_USER_MACRO) ? handle_macro(&req, resp) : -ENOTSUP;
    }

    if (rc < 0) {
        set_error(resp, "failed", rc);
    } else if (resp->which_response_type == 0) { /* not filled in by get_config / get_macro */
        set_ok(resp);
    }
    return true;
}
