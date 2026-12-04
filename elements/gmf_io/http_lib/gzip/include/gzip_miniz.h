/*
 * SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#ifndef _GZIP_MINIZ_H_
#define _GZIP_MINIZ_H_

#ifdef __cplusplus
extern "C" {
#endif  /* __cplusplus */

/**
 * @brief  Configuration for gzip using miniz
 */
typedef struct {
    int (*read_cb)(uint8_t *data, int size, void *ctx);  /*!< Read callback, returns the size read */
    int   chunk_size;                                    /*!< Chunk size, 32 when set to 0 */
    void *ctx;                                           /*!< Read context */
} gzip_miniz_cfg_t;

/**
 * @brief  Handle for gzip
 */
typedef void *gzip_miniz_handle_t;

/**
 * @brief  Initialize gzip inflate using miniz
 *
 * @param  cfg  Configuration for gzip using miniz
 *
 * @return
 *       - NULL    Input parameter wrong or no memory
 *       - Others  Handle for the gzip inflate operation
 */
gzip_miniz_handle_t gzip_miniz_init(gzip_miniz_cfg_t *cfg);

/**
 * @brief  Inflate and read data
 *
 * @param  zip       Handle for gzip
 * @param  out       Data to read after inflate
 * @param  out_size  Data size to read
 *
 * @return
 *       - >=0  Data size being read
 *       - -1   Wrong input parameter or wrong data
 *       - -2   Inflate error from miniz
 */
int gzip_miniz_read(gzip_miniz_handle_t zip, uint8_t *out, int out_size);

/**
 * @brief  Deinitialize gzip using miniz
 *
 * @param  zip  Handle for gzip
 *
 * @return
 *       - 0   On success
 *       - -1  Input parameter wrong
 */
int gzip_miniz_deinit(gzip_miniz_handle_t zip);

/**
 * @brief  Zip data into gzip format
 *
 * @param  in        Data to be zipped
 * @param  in_size   Data size to be zipped
 * @param  out       Store output gzip data
 * @param  out_size  Size of the output buffer
 *
 * @return
 *       - >=0  On success, zipped data size
 *       - -1   Wrong input parameter (`out_size` less than 18 bytes) or fail to init gzip deflate
 *       - -2   Fail to deflate
 */
int gzip_miniz_zip(const uint8_t *in, size_t in_size, uint8_t *out, int out_size);

#ifdef __cplusplus
}
#endif  /* __cplusplus */

#endif  /* _GZIP_MINIZ_H_ */
