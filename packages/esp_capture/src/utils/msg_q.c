/*
 * SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#include <string.h>
#include <stdlib.h>
#include <pthread.h>
#include <stdbool.h>
#include "msg_q.h"
#include "esp_log.h"

#define TAG "MSG_Q"

#define VERIFY_Q(q) if (q == NULL) {  \
    return -1;                        \
}

typedef struct msg_q_t {
   pthread_mutex_t  data_mutex;
   pthread_cond_t   data_cond;
   void           **data;
   const char      *name;
   int              cur;
   int              each_size;
   int              number;
   int              filled;
   bool             quit;
   bool             reset;
   bool             aborted;
   volatile int     user;
} msg_q_t;

static inline void inc_user(msg_q_t *q)
{
    q->user++;
}

static inline void dec_user(msg_q_t *q)
{
    q->user--;
    if (q->user == 0 && (q->quit || q->reset || q->aborted)) {
        pthread_cond_broadcast(&(q->data_cond));
    }
}

msg_q_handle_t msg_q_create_by_name(const char *name, int msg_number, int msg_size)
{
    if (msg_size == 0 || msg_number == 0) {
        return NULL;
    }
    msg_q_t *q = (msg_q_t *)calloc(1, sizeof(msg_q_t));
    if (q == NULL) {
        return NULL;
    }
    do {
        q->name = name;
        int ret = pthread_mutex_init(&(q->data_mutex), NULL);
        if (ret != 0) {
            break;
        }
        ret = pthread_cond_init(&q->data_cond, NULL);
        if (ret != 0) {
            break;
        }
        q->data = (void **)calloc(1, sizeof(void *) * msg_number);
        if (q->data == NULL) {
            break;
        }
        q->number = msg_number;
        int i = 0;
        for (; i < msg_number; i++) {
            q->data[i] = malloc(msg_size);
            if (q->data[i] == NULL) {
                break;
            }
        }
        if (i < msg_number) {
            break;
        }
        q->each_size = msg_size;
        return q;
    } while (0);
    msg_q_destroy(q);
    return NULL;
}

msg_q_handle_t msg_q_create(int msg_number, int msg_size)
{
    return msg_q_create_by_name("", msg_number, msg_size);
}

int msg_q_wait_consume(msg_q_handle_t q)
{
    VERIFY_Q(q);
    int ret = -1;
    pthread_mutex_lock(&(q->data_mutex));
    if (q->filled) {
        inc_user(q);
        pthread_cond_wait(&(q->data_cond), &(q->data_mutex));
        dec_user(q);
        if (q->quit == false && q->reset == false) {
            ret = 0;
        }
    } else {
        ret = 0;
    }
    pthread_mutex_unlock(&(q->data_mutex));
    return ret;
}

int msg_q_send(msg_q_handle_t q, void *msg, int size)
{
    VERIFY_Q(q);
    int ret = 0;
    if (size > q->each_size) {
        ESP_LOGE(TAG, "Size %d too big than %d", size, q->each_size);
        return -1;
    }
    pthread_mutex_lock(&(q->data_mutex));
    while (q->quit == false && q->filled >= q->number && q->reset == false && q->aborted == false) {
        inc_user(q);
        pthread_cond_wait(&(q->data_cond), &(q->data_mutex));
        dec_user(q);
    }
    /* Do not clear reset here; wakeup/reset owns that flag. */
    if (q->quit == false && q->reset == false && q->aborted == false) {
        int idx = (q->cur + q->filled) % q->number;
        memcpy(q->data[idx], msg, size);
        q->filled++;
        pthread_cond_signal(&(q->data_cond));
    } else {
        ret = -2;
    }
    pthread_mutex_unlock(&(q->data_mutex));
    return ret;
}

int msg_q_recv(msg_q_handle_t q, void *msg, int size, bool no_wait)
{
    VERIFY_Q(q);
    int ret = 0;
    if (size > q->each_size) {
        ESP_LOGE(TAG, "Message %d too big than %d", size, q->each_size);
        return -1;
    }
    pthread_mutex_lock(&(q->data_mutex));
    while (q->quit == false && q->filled == 0 && q->reset == false && q->aborted == false) {
        if (no_wait) {
            pthread_mutex_unlock(&(q->data_mutex));
            return 1;
        }
        inc_user(q);
        ret = pthread_cond_wait(&(q->data_cond), &(q->data_mutex));
        dec_user(q);
    }
    if (q->quit == false && q->reset == false && q->aborted == false) {
        memcpy(msg, q->data[q->cur], size);
        q->filled--;
        q->cur++;
        q->cur %= q->number;
        pthread_cond_signal(&(q->data_cond));
    } else {
        ret = -2;
    }
    pthread_mutex_unlock(&(q->data_mutex));
    return ret;
}

int msg_q_add_user(msg_q_handle_t q, bool dir)
{
    VERIFY_Q(q);
    pthread_mutex_lock(&(q->data_mutex));
    if (dir) {
        inc_user(q);
    } else {
        dec_user(q);
    }
    pthread_mutex_unlock(&(q->data_mutex));
    return 0;
}

int msg_q_reset(msg_q_handle_t q)
{
    VERIFY_Q(q);
    pthread_mutex_lock(&(q->data_mutex));
    q->reset = true;
    pthread_cond_broadcast(&(q->data_cond));
    while (q->user > 0) {
        pthread_cond_wait(&(q->data_cond), &(q->data_mutex));
    }
    q->cur = 0;
    q->filled = 0;
    q->reset = false;
    pthread_mutex_unlock(&(q->data_mutex));
    return 0;
}

int msg_q_set_abort(msg_q_handle_t q, bool abort)
{
    VERIFY_Q(q);
    pthread_mutex_lock(&(q->data_mutex));
    q->aborted = abort;
    if (abort) {
        pthread_cond_broadcast(&(q->data_cond));
        while (q->user > 0) {
            pthread_cond_wait(&(q->data_cond), &(q->data_mutex));
        }
    }
    pthread_mutex_unlock(&(q->data_mutex));
    return 0;
}

int msg_q_number(msg_q_handle_t q)
{
    int n = 0;
    if (q) {
        pthread_mutex_lock(&(q->data_mutex));
        n = q->filled;
        pthread_mutex_unlock(&(q->data_mutex));
    }
    return n;
}

void msg_q_destroy(msg_q_handle_t q)
{
    if (q == NULL) {
        return;
    }
    pthread_mutex_lock(&(q->data_mutex));
    q->quit = true;
    pthread_cond_broadcast(&(q->data_cond));
    while (q->user > 0) {
        pthread_cond_wait(&(q->data_cond), &(q->data_mutex));
    }
    pthread_mutex_unlock(&(q->data_mutex));

    pthread_mutex_destroy(&(q->data_mutex));
    pthread_cond_destroy(&(q->data_cond));
    if (q->data) {
        for (int i = 0; i < q->number; i++) {
            free(q->data[i]);
        }
        free(q->data);
    }
    free(q);
}
