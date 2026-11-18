/*
 * SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#include "esp_gmf_err.h"

#include "esp_gmf_pool.h"
#include "gmf_loader_setup_defaults.h"

static const char *TAG = "GMF_LOADER";

#define MOD(name)  {                                                                \
    #name, gmf_loader_setup_##name##_default, gmf_loader_teardown_##name##_default  \
}

typedef esp_gmf_err_t (*gmf_loader_mod_fn_t)(esp_gmf_pool_handle_t pool);

typedef struct {
    const char          *mod_name;
    gmf_loader_mod_fn_t  setup;
    gmf_loader_mod_fn_t  teardown;
} gmf_loader_mod_t;

static const gmf_loader_mod_t s_loader_mods[] = {
    MOD(io),
    MOD(audio_codec),
    MOD(audio_effects),
    MOD(ai_audio),
    MOD(audio_muxer),
    MOD(video_codec),
    MOD(video_effects),
    MOD(misc),
};

static void gmf_loader_note_teardown_err(esp_gmf_err_t *final_ret, esp_gmf_err_t ret, const char *name)
{
    if ((ret == ESP_GMF_ERR_OK) || (ret == ESP_GMF_ERR_INVALID_STATE)) {
        return;
    }
    ESP_LOGE(TAG, "Failed to teardown %s: %d", name, ret);
    if ((final_ret != NULL) && (*final_ret == ESP_GMF_ERR_OK)) {
        *final_ret = ret;
    }
}

static void gmf_loader_rollback_setup(esp_gmf_pool_handle_t pool, int failed_idx)
{
    for (int i = failed_idx - 1; i >= 0; --i) {
        esp_gmf_err_t ret = s_loader_mods[i].teardown(pool);
        gmf_loader_note_teardown_err(NULL, ret, s_loader_mods[i].mod_name);
    }
}

esp_gmf_err_t gmf_loader_setup_all_defaults(esp_gmf_pool_handle_t pool)
{
    ESP_GMF_NULL_CHECK(TAG, pool, return ESP_GMF_ERR_INVALID_ARG);
    const int n = sizeof(s_loader_mods) / sizeof(s_loader_mods[0]);

    for (int i = 0; i < n; ++i) {
        esp_gmf_err_t ret = s_loader_mods[i].setup(pool);
        ESP_GMF_RET_ON_ERROR(TAG, ret, {gmf_loader_rollback_setup(pool, i); return ret;},
                             "Failed to register %s", s_loader_mods[i].mod_name);
    }
    return ESP_GMF_ERR_OK;
}

esp_gmf_err_t gmf_loader_teardown_all_defaults(esp_gmf_pool_handle_t pool)
{
    ESP_GMF_NULL_CHECK(TAG, pool, return ESP_GMF_ERR_INVALID_ARG);
    esp_gmf_err_t final_ret = ESP_GMF_ERR_OK;
    const int n = sizeof(s_loader_mods) / sizeof(s_loader_mods[0]);

    for (int i = 0; i < n; ++i) {
        esp_gmf_err_t ret = s_loader_mods[i].teardown(pool);
        gmf_loader_note_teardown_err(&final_ret, ret, s_loader_mods[i].mod_name);
    }
    return final_ret;
}
