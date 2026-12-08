/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#include <inttypes.h>

#include "esp_err.h"
#include "esp_check.h"

#include "esp_sbc_dec.h"
#include "esp_sbc_enc.h"

#include "bt_audio_classic.h"
#include "bt_audio_a2dp.h"
#include "bt_audio_hfp.h"
#include "bt_audio_avrcp.h"
#include "bt_audio_pbac.h"

#if defined(CONFIG_BT_AVRCP_ENABLED) || defined(CONFIG_BT_A2DP_ENABLE) || CONFIG_BT_HFP_CLIENT_ENABLE ||  \
    CONFIG_BT_HFP_AG_ENABLE || defined(CONFIG_BT_PBAC_ENABLED)
#define BT_AUDIO_CLASSIC_HAS_PROFILE  1
#endif  /* defined(CONFIG_BT_AVRCP_ENABLED) || defined(CONFIG_BT_A2DP_ENABLE) || CONFIG_BT_HFP_CLIENT_ENABLE ||  \ */

static const char *TAG = "BT_AUD_CLASSIC";
static const uint32_t CLASSIC_ROLE_MASK = ESP_BT_AUDIO_CLASSIC_ROLE_A2DP_SRC | ESP_BT_AUDIO_CLASSIC_ROLE_A2DP_SNK | ESP_BT_AUDIO_CLASSIC_ROLE_HFP_HF | ESP_BT_AUDIO_CLASSIC_ROLE_HFP_AG | ESP_BT_AUDIO_CLASSIC_ROLE_AVRC_CT | ESP_BT_AUDIO_CLASSIC_ROLE_AVRC_TG | ESP_BT_AUDIO_CLASSIC_ROLE_PBAP_PCE;
static uint32_t initialized_roles;

static uint32_t bt_audio_classic_supported_roles(void)
{
    uint32_t roles = 0;

#ifdef CONFIG_BT_AVRCP_ENABLED
    roles |= ESP_BT_AUDIO_CLASSIC_ROLE_AVRC_CT | ESP_BT_AUDIO_CLASSIC_ROLE_AVRC_TG;
#endif  /* CONFIG_BT_AVRCP_ENABLED */
#ifdef CONFIG_BT_A2DP_ENABLE
    roles |= ESP_BT_AUDIO_CLASSIC_ROLE_A2DP_SRC | ESP_BT_AUDIO_CLASSIC_ROLE_A2DP_SNK;
#endif  /* CONFIG_BT_A2DP_ENABLE */
#if CONFIG_BT_HFP_CLIENT_ENABLE
    roles |= ESP_BT_AUDIO_CLASSIC_ROLE_HFP_HF;
#endif  /* CONFIG_BT_HFP_CLIENT_ENABLE */
#if CONFIG_BT_HFP_AG_ENABLE
    roles |= ESP_BT_AUDIO_CLASSIC_ROLE_HFP_AG;
#endif  /* CONFIG_BT_HFP_AG_ENABLE */
#ifdef CONFIG_BT_PBAC_ENABLED
    roles |= ESP_BT_AUDIO_CLASSIC_ROLE_PBAP_PCE;
#endif  /* CONFIG_BT_PBAC_ENABLED */

    return roles;
}

static esp_err_t bt_audio_classic_validate_roles(uint32_t roles)
{
    if (roles == 0 || (roles & ~CLASSIC_ROLE_MASK) != 0) {
        ESP_LOGE(TAG, "Init failed: invalid Classic role mask 0x%08" PRIx32, roles);
        return ESP_ERR_INVALID_ARG;
    }

    uint32_t unsupported_roles = roles & ~bt_audio_classic_supported_roles();
    if (unsupported_roles != 0) {
        ESP_LOGE(TAG, "Init failed: Classic roles 0x%08" PRIx32 " are not enabled by Kconfig", unsupported_roles);
        return ESP_ERR_NOT_SUPPORTED;
    }

    const uint32_t a2dp_roles = ESP_BT_AUDIO_CLASSIC_ROLE_A2DP_SRC | ESP_BT_AUDIO_CLASSIC_ROLE_A2DP_SNK;
    if ((roles & a2dp_roles) == a2dp_roles) {
        ESP_LOGE(TAG, "Init failed: A2DP source and A2DP sink cannot run simultaneously");
        return ESP_ERR_INVALID_ARG;
    }

    const uint32_t hfp_roles = ESP_BT_AUDIO_CLASSIC_ROLE_HFP_HF | ESP_BT_AUDIO_CLASSIC_ROLE_HFP_AG;
    if ((roles & hfp_roles) == hfp_roles) {
        ESP_LOGE(TAG, "Init failed: HFP HF and HFP AG cannot run simultaneously");
        return ESP_ERR_INVALID_ARG;
    }

    return ESP_OK;
}

#ifdef BT_AUDIO_CLASSIC_HAS_PROFILE
static esp_err_t bt_audio_classic_role_deinit(uint32_t role, const char *name, esp_err_t (*deinit)(void))
{
    if ((initialized_roles & role) == 0) {
        return ESP_OK;
    }

    esp_err_t ret = deinit();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Deinit '%s' failed: %s", name, esp_err_to_name(ret));
        return ret;
    }
    initialized_roles &= ~role;
    return ESP_OK;
}
#endif  /* BT_AUDIO_CLASSIC_HAS_PROFILE */

esp_err_t bt_audio_classic_init(const esp_bt_audio_classic_cfg_t *classic_config)
{
    esp_err_t ret;

    if (initialized_roles != 0) {
        ESP_LOGE(TAG, "Classic audio already initialized");
        return ESP_ERR_INVALID_STATE;
    }
    if (classic_config == NULL) {
        ESP_LOGE(TAG, "Classic audio config is NULL");
        return ESP_ERR_INVALID_ARG;
    }
    ret = bt_audio_classic_validate_roles(classic_config->roles);
    if (ret != ESP_OK) {
        return ret;  /* Helper already logged */
    }
    esp_sbc_dec_register();
    esp_sbc_enc_register();

#ifdef CONFIG_BT_AVRCP_ENABLED
    if (classic_config->roles & ESP_BT_AUDIO_CLASSIC_ROLE_AVRC_CT) {
        ret = bt_audio_avrcp_ct_init();
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Init 'AVRCP CT' failed: %s", esp_err_to_name(ret));
            goto fail;
        }
        initialized_roles |= ESP_BT_AUDIO_CLASSIC_ROLE_AVRC_CT;
    }
    if (classic_config->roles & ESP_BT_AUDIO_CLASSIC_ROLE_AVRC_TG) {
        ret = bt_audio_avrcp_tg_init();
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Init 'AVRCP TG' failed: %s", esp_err_to_name(ret));
            goto fail;
        }
        initialized_roles |= ESP_BT_AUDIO_CLASSIC_ROLE_AVRC_TG;
    }
#endif  /* CONFIG_BT_AVRCP_ENABLED */
#ifdef CONFIG_BT_A2DP_ENABLE
    if (classic_config->roles & ESP_BT_AUDIO_CLASSIC_ROLE_A2DP_SRC) {
        ret = bt_audio_a2dp_src_init(classic_config);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Init 'A2DP source' failed: %s", esp_err_to_name(ret));
            goto fail;
        }
        initialized_roles |= ESP_BT_AUDIO_CLASSIC_ROLE_A2DP_SRC;
    }
    if (classic_config->roles & ESP_BT_AUDIO_CLASSIC_ROLE_A2DP_SNK) {
        ret = bt_audio_a2dp_sink_init();
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Init 'A2DP sink' failed: %s", esp_err_to_name(ret));
            goto fail;
        }
        initialized_roles |= ESP_BT_AUDIO_CLASSIC_ROLE_A2DP_SNK;
    }
#endif  /* CONFIG_BT_A2DP_ENABLE */
#if CONFIG_BT_HFP_CLIENT_ENABLE
    if (classic_config->roles & ESP_BT_AUDIO_CLASSIC_ROLE_HFP_HF) {
        ret = bt_audio_hfp_hf_init();
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Init 'HFP HF' failed: %s", esp_err_to_name(ret));
            goto fail;
        }
        initialized_roles |= ESP_BT_AUDIO_CLASSIC_ROLE_HFP_HF;
    }
#endif  /* CONFIG_BT_HFP_CLIENT_ENABLE */
#if CONFIG_BT_HFP_AG_ENABLE
    if (classic_config->roles & ESP_BT_AUDIO_CLASSIC_ROLE_HFP_AG) {
        ret = bt_audio_hfp_ag_init();
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Init 'HFP AG' failed: %s", esp_err_to_name(ret));
            goto fail;
        }
        initialized_roles |= ESP_BT_AUDIO_CLASSIC_ROLE_HFP_AG;
    }
#endif  /* CONFIG_BT_HFP_AG_ENABLE */
#ifdef CONFIG_BT_PBAC_ENABLED
    if (classic_config->roles & ESP_BT_AUDIO_CLASSIC_ROLE_PBAP_PCE) {
        ret = bt_audio_pbac_init();
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Init 'PBAP PCE' failed: %s", esp_err_to_name(ret));
            goto fail;
        }
        initialized_roles |= ESP_BT_AUDIO_CLASSIC_ROLE_PBAP_PCE;
    }
#endif  /* CONFIG_BT_PBAC_ENABLED */
    return ESP_OK;

fail:
    bt_audio_classic_deinit();
    return ret;
}

esp_err_t bt_audio_classic_deinit()
{
    esp_err_t ret = ESP_OK;
#ifdef BT_AUDIO_CLASSIC_HAS_PROFILE
    esp_err_t role_ret;
#endif  /* BT_AUDIO_CLASSIC_HAS_PROFILE */

    if (initialized_roles == 0) {
        return ESP_OK;
    }

#ifdef CONFIG_BT_PBAC_ENABLED
    role_ret = bt_audio_classic_role_deinit(ESP_BT_AUDIO_CLASSIC_ROLE_PBAP_PCE, "PBAP PCE",
                                            bt_audio_pbac_deinit);
    if (ret == ESP_OK && role_ret != ESP_OK) {
        ret = role_ret;
    }
#endif  /* CONFIG_BT_PBAC_ENABLED */
#if CONFIG_BT_HFP_AG_ENABLE
    role_ret = bt_audio_classic_role_deinit(ESP_BT_AUDIO_CLASSIC_ROLE_HFP_AG, "HFP AG",
                                            bt_audio_hfp_ag_deinit);
    if (ret == ESP_OK && role_ret != ESP_OK) {
        ret = role_ret;
    }
#endif  /* CONFIG_BT_HFP_AG_ENABLE */
#if CONFIG_BT_HFP_CLIENT_ENABLE
    role_ret = bt_audio_classic_role_deinit(ESP_BT_AUDIO_CLASSIC_ROLE_HFP_HF, "HFP HF",
                                            bt_audio_hfp_hf_deinit);
    if (ret == ESP_OK && role_ret != ESP_OK) {
        ret = role_ret;
    }
#endif  /* CONFIG_BT_HFP_CLIENT_ENABLE */
#ifdef CONFIG_BT_A2DP_ENABLE
    role_ret = bt_audio_classic_role_deinit(ESP_BT_AUDIO_CLASSIC_ROLE_A2DP_SNK, "A2DP sink",
                                            bt_audio_a2dp_sink_deinit);
    if (ret == ESP_OK && role_ret != ESP_OK) {
        ret = role_ret;
    }
    role_ret = bt_audio_classic_role_deinit(ESP_BT_AUDIO_CLASSIC_ROLE_A2DP_SRC, "A2DP source",
                                            bt_audio_a2dp_src_deinit);
    if (ret == ESP_OK && role_ret != ESP_OK) {
        ret = role_ret;
    }
#endif  /* CONFIG_BT_A2DP_ENABLE */
#ifdef CONFIG_BT_AVRCP_ENABLED
    role_ret = bt_audio_classic_role_deinit(ESP_BT_AUDIO_CLASSIC_ROLE_AVRC_TG, "AVRCP TG",
                                            bt_audio_avrcp_tg_deinit);
    if (ret == ESP_OK && role_ret != ESP_OK) {
        ret = role_ret;
    }
    role_ret = bt_audio_classic_role_deinit(ESP_BT_AUDIO_CLASSIC_ROLE_AVRC_CT, "AVRCP CT",
                                            bt_audio_avrcp_ct_deinit);
    if (ret == ESP_OK && role_ret != ESP_OK) {
        ret = role_ret;
    }
#endif  /* CONFIG_BT_AVRCP_ENABLED */

    return ret;
}
