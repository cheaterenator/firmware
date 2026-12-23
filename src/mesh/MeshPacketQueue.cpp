#include "MeshPacketQueue.h"
#include "NodeDB.h"
#include "Throttle.h"
#include "UptimeClock.h"
#include "configuration.h"
#include <assert.h>

#include <algorithm>
#include <iterator>

/// @return the priority of the specified packet
inline uint32_t getPriority(const meshtastic_MeshPacket *p)
{
    auto pri = p->priority;
    return pri;
}

/// @return "true" if "p1" is ordered before "p2"
bool CompareMeshPacketFunc(const meshtastic_MeshPacket *p1, const meshtastic_MeshPacket *p2)
{
    assert(p1 && p2);

    // If one packet is in the late transmit window, prefer the other one
    if ((bool)p1->tx_after != (bool)p2->tx_after) {
        return !p1->tx_after;
    }

    auto p1p = getPriority(p1), p2p = getPriority(p2);
    // If priorities differ, use that
    // for equal priorities, prefer packets already on mesh.
    return (p1p != p2p) ? (p1p > p2p) : (!isFromUs(p1) && isFromUs(p2));
}

MeshPacketQueue::MeshPacketQueue(size_t _maxLen) : maxLen(_maxLen) {}

bool MeshPacketQueue::empty()
{
    return queue.empty();
}

/**
 * Some clients might not properly set priority, therefore we fix it here.
 */
void fixPriority(meshtastic_MeshPacket *p)
{
    // We might receive acks from other nodes (and since generated remotely, they won't have priority assigned.  Check for that
    // and fix it
    if (p->priority == meshtastic_MeshPacket_Priority_UNSET) {
        // if a reliable message give a bit higher default priority
        p->priority = (p->want_ack ? meshtastic_MeshPacket_Priority_RELIABLE : meshtastic_MeshPacket_Priority_DEFAULT);
        if (p->which_payload_variant == meshtastic_MeshPacket_decoded_tag) {
            // if acks/naks give very high priority
            if (p->decoded.portnum == meshtastic_PortNum_ROUTING_APP) {
                p->priority = meshtastic_MeshPacket_Priority_ACK;
                // if text or admin, give high priority
            } else if (p->decoded.portnum == meshtastic_PortNum_TEXT_MESSAGE_APP ||
                       p->decoded.portnum == meshtastic_PortNum_ADMIN_APP) {
                p->priority = meshtastic_MeshPacket_Priority_HIGH;
                // if it is a response, give higher priority to let it arrive early and stop the request being relayed
            } else if (p->decoded.request_id != 0) {
                p->priority = meshtastic_MeshPacket_Priority_RESPONSE;
                // Also if we want a response, give a bit higher priority
            } else if (p->decoded.want_response) {
                p->priority = meshtastic_MeshPacket_Priority_RELIABLE;
            }
        }
    }
}

/** enqueue a packet, return false if full */
bool MeshPacketQueue::enqueue(meshtastic_MeshPacket *p, bool *dropped)
{
    // no space - try to replace a lower priority packet in the queue
    if (queue.size() >= maxLen) {
        bool replaced = replaceLowerPriorityPacket(p);
        if (!replaced) {
            LOG_WARN("TX queue is full, and there is no lower-priority packet available to evict in favour of 0x%08x", p->id);
        }
        if (dropped) {
            *dropped = true;
        }
        return replaced;
    }

    if (dropped) {
        *dropped = false;
    }

    // Find the correct position using upper_bound to maintain a stable order
    auto it = std::upper_bound(queue.begin(), queue.end(), p, CompareMeshPacketFunc);
    queue.insert(it, p); // Insert packet at the found position
    return true;
}

meshtastic_MeshPacket *MeshPacketQueue::dequeue()
{
    if (empty()) {
        return NULL;
    }

    auto *p = queue.front();
    queue.erase(queue.begin()); // Remove the highest-priority packet
    return p;
}

meshtastic_MeshPacket *MeshPacketQueue::getFront()
{
    if (empty()) {
        return NULL;
    }

    auto *p = queue.front();
    return p;
}

/** Get a packet from this queue. Returns a pointer to the packet, or NULL if not found. */
meshtastic_MeshPacket *MeshPacketQueue::getPacketFromQueue(NodeNum from, PacketId id)
{
    for (auto it = queue.begin(); it != queue.end(); it++) {
        auto p = (*it);
        if (getFrom(p) == from && p->id == id) {
            return p;
        }
    }

    return NULL;
}

/** Attempt to find and remove a packet from this queue.  Returns a pointer to the removed packet, or NULL if not found */
meshtastic_MeshPacket *MeshPacketQueue::remove(NodeNum from, PacketId id, bool tx_normal, bool tx_late, uint8_t hop_limit_lt,
                                               NodeNum addressed_to)
{
    for (auto it = queue.begin(); it != queue.end(); it++) {
        auto p = (*it);
        if (getFrom(p) == from && p->id == id && ((tx_normal && !p->tx_after) || (tx_late && p->tx_after)) &&
            (!hop_limit_lt || p->hop_limit < hop_limit_lt) && (!addressed_to || p->to == addressed_to)) {
            queue.erase(it);
            return p;
        }
    }

    return NULL;
}

/* Attempt to find a packet from this queue. Return true if it was found. */
bool MeshPacketQueue::find(const NodeNum from, const PacketId id)
{
    return getPacketFromQueue(from, id) != NULL;
}

/**
 * Whether the late packet 'q' may give up its TX queue slot to 'p'. Another node has already put a late packet on air,
 * so ours is only a second copy and the cheapest packet to lose - but never to a less important one.
 */
static bool lateYieldsTo(const meshtastic_MeshPacket *q, const meshtastic_MeshPacket *p, uint32_t now)
{
    if (q->priority > p->priority)
        return false;
    if (!p->tx_after || q->priority < p->priority)
        return true; // nobody has relayed 'p' yet, or it matters more
    // Both late at one priority: keep whichever is due first. Elapsed times only order two deadlines that have both
    // passed: a future one subtracts to a near-2^32 elapsed and would read as the most overdue packet in the queue.
    return Throttle::deadlinePassedAt(now, q->tx_after) && Throttle::deadlinePassedAt(now, p->tx_after) &&
           (uint32_t)(now - q->tx_after) < (uint32_t)(now - p->tx_after);
}

// Whether late packet 'a' is further past its deadline than late packet 'b'. A deadline still ahead is never overdue.
static bool moreOverdue(const meshtastic_MeshPacket *a, const meshtastic_MeshPacket *b, uint32_t now)
{
    if (!Throttle::deadlinePassedAt(now, a->tx_after))
        return false;
    return !Throttle::deadlinePassedAt(now, b->tx_after) || (uint32_t)(now - a->tx_after) > (uint32_t)(now - b->tx_after);
}

/**
 * Attempt to find a packet in the queue to give up for the provided one, and replace it: a late packet of the same or
 * lower priority first, and only then a lower-priority packet nobody has relayed yet.
 * @return True if the replacement succeeded, false otherwise
 */
bool MeshPacketQueue::replaceLowerPriorityPacket(meshtastic_MeshPacket *p)
{
    auto replace = [&](std::vector<meshtastic_MeshPacket *>::reverse_iterator it) {
        meshtastic_MeshPacket *victim = *it;
        queue.erase(std::next(it).base());
        packetPool.release(victim);
        // Insert the new packet in the correct order
        enqueue(p);
        return true;
    };

    // Every late packet is a candidate, not only the back one: that is the one clamped last, so the likeliest to still
    // be inside its window. The lowest priority goes; among equals the most overdue one, whose copy another node put on
    // air longest ago, and with none overdue the one furthest back.
    const uint32_t now = Time::getMillis();
    auto victim = queue.rend();
    for (auto it = queue.rbegin(); it != queue.rend(); ++it) {
        if (!(*it)->tx_after || !lateYieldsTo(*it, p, now))
            continue;
        if (victim == queue.rend() || (*it)->priority < (*victim)->priority ||
            ((*it)->priority == (*victim)->priority && moreOverdue(*it, *victim, now)))
            victim = it;
    }
    if (victim != queue.rend()) {
        LOG_WARN("Dropping late packet 0x%08x with TX delay %dms to make room in the TX queue for packet 0x%08x", (*victim)->id,
                 (int32_t)((*victim)->tx_after - now), p->id);
        return replace(victim);
    }

    // The last packet that is not late is the lowest-priority one of them
    for (auto it = queue.rbegin(); it != queue.rend(); ++it) {
        if ((*it)->tx_after)
            continue;
        if ((*it)->priority >= p->priority)
            return false;
        LOG_WARN("Dropping packet 0x%08x to make room in the TX queue for higher-priority packet 0x%08x", (*it)->id, p->id);
        return replace(it);
    }

    return false;
}