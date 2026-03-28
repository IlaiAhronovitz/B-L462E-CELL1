/**
  ******************************************************************************
  * @file    alarm_app.c
  * @brief   Motion-triggered cellular alarm — main application thread
  *
  * Replaces tcp_echo_client.c. Implements the sample_start() interface
  * expected by app_netxduo.c.
  *
  * State machine:
  *   IDLE      — waiting for motion_detected_flag (set by EXTI2 ISR)
  *   ALARMING  — LED on, send ntfy.sh POST, LED off, back to IDLE
  *
  * Phases covered:
  *   Phase 2: motion_init() prints WHO_AM_I
  *   Phase 3: waits for NX_IP_LINK_ENABLED (LTE-M connected)
  *   Phase 4: notify_send() HTTP POST
  *   Phase 5: motion_exti_init() arms PC2 interrupt
  *   Phase 7: full integration
  ******************************************************************************
  */

#include "app_netxduo.h"
#include "motion.h"
#include "notify.h"
#include "tx_api.h"
#include "nx_api.h"
#include "nxd_dns.h"
#include "dc_common.h"
#include "cellular_service_datacache.h"
#include <stdio.h>
#include <string.h>

#define LOG(fmt, ...) printf("[ALARM] " fmt "\r\n", ##__VA_ARGS__)

/* Change this to your ntfy.sh topic */
#define NTFY_TOPIC  "b-l462e-alarm-changeme"

/* Stack + thread */
#define ALARM_THREAD_STACK_SIZE  (4096U)
static TX_THREAD           alarm_thread;
static ULONG               alarm_thread_stack[ALARM_THREAD_STACK_SIZE / sizeof(ULONG)];

static NX_IP          *g_ip_ptr;
static NX_PACKET_POOL *g_pool_ptr;

/* ------------------------------------------------------------------ */
/* LED helpers                                                          */
/* ------------------------------------------------------------------ */

static void led_on(void)
{
    HAL_GPIO_WritePin(LED_PORT, LED_PIN, GPIO_PIN_SET);
}

static void led_off(void)
{
    HAL_GPIO_WritePin(LED_PORT, LED_PIN, GPIO_PIN_RESET);
}

/* ------------------------------------------------------------------ */
/* Alarm thread                                                         */
/* ------------------------------------------------------------------ */

static VOID alarm_thread_entry(ULONG arg)
{
    (void)arg;
    ULONG link_status;

    LOG("Alarm thread started");

    /* Print eSIM ICCID — needed to register at iot.1global.com */
    tx_thread_sleep(300); /* wait 3s for cellular stack to init SIM */
    dc_cellular_info_t cell_info;
    memset(&cell_info, 0, sizeof(cell_info));
    if (dc_com_read(&dc_com_db, DC_CELLULAR_INFO, (void*)&cell_info, sizeof(cell_info)) == DC_COM_OK) {
        LOG("SIM ICCID: %s", (char*)cell_info.iccid);
    } else {
        LOG("ICCID not ready yet");
    }

    /* Phase 2: init accelerometer, print WHO_AM_I */
    if (motion_init() != 0) {
        LOG("motion_init FAILED — halting");
        for (;;) { tx_thread_sleep(100); }
    }

    /* Phase 3: wait for LTE-M link */
    LOG("Waiting for LTE-M link...");
    while (nx_ip_interface_status_check(g_ip_ptr, 0U,
           NX_IP_LINK_ENABLED, &link_status, TX_WAIT_FOREVER) != NX_SUCCESS)
    {
        tx_thread_sleep(100);
    }
    LOG("LTE-M link UP");

    /* Phase 4 smoke test: send one notification on boot */
    LOG("Sending boot notification...");
    notify_send(g_ip_ptr, g_pool_ptr, NTFY_TOPIC, "Alarm system online");

    /* Phase 5: arm motion interrupt */
    motion_exti_init();
    LOG("Motion interrupt armed — waiting for events");

    /* Main loop */
    for (;;)
    {
        if (motion_detected_flag)
        {
            motion_detected_flag = 0;
            LOG("Motion detected!");

            led_on();
            notify_send(g_ip_ptr, g_pool_ptr, NTFY_TOPIC, "Motion detected!");
            led_off();

            /* Re-arm: clear accelerometer latch */
            motion_clear_interrupt();
        }

        tx_thread_sleep(10);  /* 100 ms polling interval */
    }
}

/* ------------------------------------------------------------------ */
/* sample_init / sample_start — called by app_netxduo.c                */
/* ------------------------------------------------------------------ */

VOID sample_init(void)
{
    /* Nothing to pre-init before kernel starts */
}

VOID sample_start(NX_IP *ip_ptr, NX_PACKET_POOL *pool_ptr,
                  NX_DNS *dns_ptr,
                  UINT(*unix_time_callback)(ULONG *unix_time))
{
    (void)dns_ptr;
    (void)unix_time_callback;

    g_ip_ptr   = ip_ptr;
    g_pool_ptr = pool_ptr;

    UINT status = tx_thread_create(
        &alarm_thread,
        (CHAR *)"Alarm Thread",
        alarm_thread_entry,
        0,
        alarm_thread_stack,
        sizeof(alarm_thread_stack),
        DEFAULT_PRIORITY + 2U,
        DEFAULT_PRIORITY + 2U,
        TX_NO_TIME_SLICE,
        TX_AUTO_START);

    if (status != TX_SUCCESS) {
        printf("[ALARM] thread create fail: %u\r\n", status);
        for (;;) {}
    }
}
