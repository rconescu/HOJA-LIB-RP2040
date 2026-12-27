#ifndef GCU_SECURE_BLE_SESSION_H
#define GCU_SECURE_BLE_SESSION_H

#include <stdbool.h>
#include <stdint.h>

// Isolated policy for a future authenticated configuration service. The caller
// must still ask FLOSS for the current security level before every write.
#define GCU_SECURE_SESSION_US UINT64_C(120000000)

typedef struct {
    uint64_t opened_us;
    uint64_t last_activity_us;
    uint64_t link_epoch;
    uint16_t connection;
    uint8_t security_level;
    bool active;
} gcu_secure_session_t;

void gcu_secure_session_close(gcu_secure_session_t *session);
bool gcu_secure_session_open(gcu_secure_session_t *session, uint16_t connection,
                             uint64_t link_epoch,
                             uint64_t now_us, bool gameplay_active,
                             bool legacy_config_active);
void gcu_secure_session_security(gcu_secure_session_t *session, uint16_t connection,
                                 uint64_t link_epoch,
                                 uint8_t security_level);
void gcu_secure_session_disconnected(gcu_secure_session_t *session, uint16_t connection,
                                     uint64_t link_epoch);
void gcu_secure_session_tick(gcu_secure_session_t *session, uint64_t now_us,
                             bool gameplay_active, bool legacy_config_active);
bool gcu_secure_session_write_allowed(gcu_secure_session_t *session,
                                      uint16_t connection, uint64_t link_epoch,
                                      uint8_t current_security_level,
                                      uint64_t now_us, bool gameplay_active,
                                      bool legacy_config_active);
bool gcu_secure_session_check_write(gcu_secure_session_t *session,
                                    uint16_t connection, uint64_t link_epoch,
                                    uint8_t current_security_level,
                                    uint64_t now_us, bool gameplay_active,
                                    bool legacy_config_active,
                                    bool refresh_activity);

#endif
