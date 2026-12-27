#include "secure_session.h"

#include <string.h>

void gcu_secure_session_close(gcu_secure_session_t *session)
{
    if (session)
        memset(session, 0, sizeof(*session));
}

bool gcu_secure_session_open(gcu_secure_session_t *session, uint16_t connection,
                             uint64_t link_epoch,
                             uint64_t now_us, bool gameplay_active,
                             bool legacy_config_active)
{
    if (!session || session->active || connection == UINT16_MAX || !link_epoch ||
        gameplay_active || legacy_config_active)
        return false;
    gcu_secure_session_close(session);
    session->connection = connection;
    session->link_epoch = link_epoch;
    session->opened_us = now_us;
    session->last_activity_us = now_us;
    session->active = true;
    return true;
}

void gcu_secure_session_security(gcu_secure_session_t *session, uint16_t connection,
                                 uint64_t link_epoch,
                                 uint8_t security_level)
{
    if (!session || !session->active || session->connection != connection ||
        session->link_epoch != link_epoch)
        return;
    if (security_level != 4)
    {
        // A downgraded or invalid security state terminates the mode. A new
        // physical activation is required before another privileged write.
        gcu_secure_session_close(session);
        return;
    }
    session->security_level = security_level;
}

void gcu_secure_session_disconnected(gcu_secure_session_t *session, uint16_t connection,
                                     uint64_t link_epoch)
{
    if (session && session->active && session->connection == connection &&
        session->link_epoch == link_epoch)
        gcu_secure_session_close(session);
}

void gcu_secure_session_tick(gcu_secure_session_t *session, uint64_t now_us,
                             bool gameplay_active, bool legacy_config_active)
{
    if (!session || !session->active)
        return;
    if (now_us < session->last_activity_us || now_us < session->opened_us ||
        now_us - session->opened_us >= GCU_SECURE_SESSION_US ||
        gameplay_active || legacy_config_active)
        gcu_secure_session_close(session);
}

bool gcu_secure_session_write_allowed(gcu_secure_session_t *session,
                                      uint16_t connection, uint64_t link_epoch,
                                      uint8_t current_security_level,
                                      uint64_t now_us, bool gameplay_active,
                                      bool legacy_config_active)
{
    return gcu_secure_session_check_write(session, connection, link_epoch,
                                          current_security_level, now_us,
                                          gameplay_active, legacy_config_active,
                                          true);
}

bool gcu_secure_session_check_write(gcu_secure_session_t *session,
                                    uint16_t connection, uint64_t link_epoch,
                                    uint8_t current_security_level,
                                    uint64_t now_us, bool gameplay_active,
                                    bool legacy_config_active,
                                    bool refresh_activity)
{
    if (!session || !session->active || session->connection != connection ||
        session->link_epoch != link_epoch)
        return false;
    gcu_secure_session_tick(session, now_us, gameplay_active, legacy_config_active);
    if (!session->active || current_security_level != 4 || session->security_level != 4)
    {
        gcu_secure_session_close(session);
        return false;
    }
    if (refresh_activity)
        session->last_activity_us = now_us;
    return true;
}
