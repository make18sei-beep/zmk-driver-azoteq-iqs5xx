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
#include <zephyr/logging/log.h>
#include <zmk/studio/custom.h>
#include <sora46/tp/tp.pb.h>
#include <sora46/tp_store.h>

LOG_MODULE_DECLARE(sora46_tp, CONFIG_ZMK_LOG_LEVEL);

static struct zmk_rpc_custom_subsystem_meta sora46_tp_meta = {
    ZMK_RPC_CUSTOM_SUBSYSTEM_UI_URLS("http://localhost:5174/"),
    .security = ZMK_STUDIO_RPC_HANDLER_SECURED,
};

ZMK_RPC_CUSTOM_SUBSYSTEM(sora46_tp, &sora46_tp_meta, sora46_tp_handle);
ZMK_RPC_CUSTOM_SUBSYSTEM_RESPONSE_BUFFER(sora46_tp, sora46_tp_Response);

static void set_error(sora46_tp_Response *resp, const char *msg, int rc) {
    resp->which_response_type = sora46_tp_Response_error_tag;
    snprintf(resp->response_type.error.message, sizeof(resp->response_type.error.message),
             "%s (%d)", msg, rc);
}

static void set_ok(sora46_tp_Response *resp) {
    resp->which_response_type = sora46_tp_Response_ok_tag;
    resp->response_type.ok.dirty = sora46_tp_dirty();
}

static int get_config(uint8_t pad, sora46_tp_Response *resp) {
    sora46_tp_PadConfig *c = &resp->response_type.config;
    resp->which_response_type = sora46_tp_Response_config_tag;
    c->pad = pad;
    c->present = sora46_tp_pad_present(pad);
    c->dirty = sora46_tp_dirty();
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
        break;
    case sora46_tp_Request_discard_tag:
        rc = sora46_tp_discard();
        break;
    case sora46_tp_Request_reset_tag:
        rc = sora46_tp_reset(req.request_type.reset.pad);
        break;
    default:
        rc = -ENOTSUP;
    }

    if (rc < 0) {
        set_error(resp, "failed", rc);
    } else if (req.which_request_type != sora46_tp_Request_get_config_tag) {
        set_ok(resp);
    }
    return true;
}
