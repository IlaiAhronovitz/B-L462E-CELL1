/**
  ******************************************************************************
  * @file    notify.h
  * @brief   HTTP POST notification to ntfy.sh over plain TCP port 80
  *
  * Phase 4: send "Motion detected!" to ntfy.sh topic via NetXDuo NX_TCP_SOCKET
  ******************************************************************************
  */
#ifndef NOTIFY_H
#define NOTIFY_H

#include "nx_api.h"

/**
  * @brief  Send a plain HTTP POST to http://ntfy.sh/<topic>
  *         Must be called from a ThreadX thread (uses tx_thread_sleep internally).
  * @param  ip_ptr   NX_IP instance (from sample_start)
  * @param  pool_ptr Packet pool (from sample_start)
  * @param  topic    ntfy.sh topic string, e.g. "b-l462e-alarm-abc123"
  * @param  message  Body text to send
  * @retval 0 = OK, non-zero = error code
  */
int notify_send(NX_IP *ip_ptr, NX_PACKET_POOL *pool_ptr,
                const char *topic, const char *message);

#endif /* NOTIFY_H */
