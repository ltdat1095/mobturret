/*
 * MobTurret A55 <-> M33 IPC frame layer (M33 side).
 *
 * Wire format: ../../../../IPC.md (canonical). Little-endian, 12-byte
 * header, CRC-16/CCITT-FALSE trailer, padded to 4 bytes.
 *
 * Transport-agnostic: rpmsg_hello.c feeds inbound buffers to
 * ipc_on_rx() and provides ipc_transport_send().
 *
 * This build is READ-ONLY towards the servos: MSG_SET_TARGET and
 * MSG_FIRE are answered with ACK_UNSUPPORTED (IPC.md versioning rule).
 */
#ifndef MOBTURRET_IPC_H
#define MOBTURRET_IPC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define IPC_PROTOCOL_VER   1U
#define IPC_HEADER_LEN     12U
#define IPC_CRC_LEN        2U
#define IPC_MAX_PAYLOAD    256U
#define IPC_MAX_FRAME      (IPC_HEADER_LEN + IPC_MAX_PAYLOAD + IPC_CRC_LEN + 2U)

#define IPC_FLAG_ACK       0x01U

/* A55 -> M33 */
#define MSG_SET_TARGET      0x0001U
#define MSG_FIRE            0x0002U
#define MSG_MODE            0x0003U
#define MSG_HEARTBEAT       0x0004U
#define MSG_CONFIG          0x0005U
#define MSG_EMERGENCY_STOP  0x0006U
#define MSG_PING            0x0007U
/* Bring-up only (IPC.md: new ids need no ver bump). Payload:
 * servo_id (u8), dir (i8, +1/-1), steps (u8, 1..MAX_STEPS_PER_SESSION),
 * reserved (u8). Executes the SERVO_SETUP.md §0.2 step protocol; MSG_ACK
 * when done (ACK_FAULT detail = JOG_ABORT_* on abort). */
#define MSG_SERVO_JOG       0x0010U
/* Joystick rate (dc-control `aim`): yaw (i16), pitch (i16), each
 * -1000..1000 = -1..+1 (+yaw = right). No ACK expected (sent at ~20 Hz).
 * Dead-man: the M33 stops when no SET_RATE arrives for SET_RATE_DEADMAN_MS. */
#define MSG_SET_RATE        0x0011U
#define SET_RATE_DEADMAN_MS 150U

/* M33 -> A55 */
#define MSG_TELEMETRY       0x0081U
#define MSG_ACK             0x0082U
#define MSG_ALERT           0x0083U
#define MSG_PONG            0x0084U
#define MSG_SERVO_DIAG      0x0085U

/* MSG_ACK.status */
#define ACK_OK              0U
#define ACK_BUSY            1U
#define ACK_BAD_PAYLOAD     2U
#define ACK_UNSUPPORTED     3U
#define ACK_FAULT           4U

/* MSG_ALERT.code */
#define ALERT_LOW_VOLT      0x0001U
#define ALERT_OVERCURRENT   0x0002U
#define ALERT_OVERTEMP      0x0003U
#define ALERT_STALL         0x0004U
#define ALERT_SEQ_GAP       0x0005U
#define ALERT_WATCHDOG      0x0006U

/* MSG_MODE.mode */
#define MODE_MANUAL         0U
#define MODE_AUTO           1U
#define MODE_SAFE           2U

#define IPC_WATCHDOG_MS     3000U

/* CRC-16/CCITT-FALSE: poly 0x1021, init 0xFFFF, no reflect, no xorout. */
uint16_t ipc_crc16(const uint8_t *data, size_t len);

/* Build a frame into out (>= IPC_MAX_FRAME bytes). Returns the frame
 * length, or 0 if the payload is too long. */
size_t ipc_build_frame(uint8_t *out, uint16_t msg_id, uint8_t flags,
		       uint32_t seq, const uint8_t *payload, uint16_t len);

/* Called by the transport for every inbound RPMsg message. */
void ipc_on_rx(const uint8_t *buf, size_t len);

/* Called once the transport can send (endpoint created). */
void ipc_link_up(void);

/* 1 Hz housekeeping: heartbeat + watchdog. Call from a thread. */
void ipc_tick(uint32_t now_ms);

/* Servo feedback (read-only). Safe to call from the servo thread. */
void ipc_send_servo_diag(uint8_t servo_id, uint16_t pos, uint16_t load,
			 uint16_t voltage_mv, int8_t temp_c);

/* JOG abort reasons (MSG_ACK.detail with ACK_FAULT / ACK_BUSY) */
#define JOG_ABORT_BUS         1U  /* servo did not answer a read/write */
#define JOG_ABORT_NOT_STOPPED 2U  /* still moving after stop */
#define JOG_ABORT_NO_MOTION   3U  /* PRESENT_SPEED 0 / no delta while driving */
#define JOG_ABORT_DELTA       4U  /* |delta| > MAX_DELTA_PER_STEP */
#define JOG_ABORT_OVERTEMP    5U
#define JOG_ABORT_SESSION_CAP 6U  /* MAX_STEPS_PER_SESSION reached */
#define JOG_ABORT_INTERRUPTED 7U  /* e-stop / mode change mid-session */
#define JOG_ABORT_QUEUE_FULL  8U

void ipc_send_ack(uint16_t orig_id, uint8_t status, uint16_t detail);
void ipc_send_alert(uint16_t code, uint32_t param);

/* Provided by the servo thread (main.cpp). */
void servo_set_rate(int16_t yaw, int16_t pitch);

/* Provided by the servo thread (main.cpp). Returns false if busy. */
bool servo_request_jog(uint8_t servo_id, int8_t dir, uint8_t steps);

uint8_t ipc_mode(void);
bool ipc_estop_latched(void);

/* Provided by the transport (rpmsg_hello.c). Returns <0 on error. */
int ipc_transport_send(const uint8_t *buf, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* MOBTURRET_IPC_H */
