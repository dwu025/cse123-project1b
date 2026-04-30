#include "host.h"
#include <assert.h>
#include "switch.h"

static int frame_is_corrupted(Frame* frame) {
    uint8_t received_crc = frame->crc8;
    frame->crc8 = 0;

    char* buf = convert_frame_to_char(frame);
    uint8_t computed_crc = compute_crc8(buf);
    free(buf);

    frame->crc8 = received_crc;
    return (computed_crc != received_crc);
}

static void set_frame_crc(Frame* frame) {
    uint8_t saved_crc = frame->crc8;
    frame->crc8 = 0;

    char* buf = convert_frame_to_char(frame);
    uint8_t crc = compute_crc8(buf);
    free(buf);

    frame->crc8 = crc;
    (void)saved_crc;
}

static int seq_in_receive_window(uint8_t expected, uint8_t seq) {
    int diff = seq_num_diff(expected, seq);
    return (diff >= 0 && diff < glb_sysconfig.window_size);
}

static void ensure_msg_buffer_capacity(RecvSenderState* rs, int extra_needed) {
    if (rs->msg_buffer_len + extra_needed <= rs->msg_buffer_cap) {
        return;
    }

    int new_cap = rs->msg_buffer_cap;
    while (rs->msg_buffer_len + extra_needed > new_cap) {
        new_cap *= 2;
    }

    char* new_buf = calloc(new_cap, sizeof(char));
    assert(new_buf != NULL);
    memcpy(new_buf, rs->msg_buffer, rs->msg_buffer_len);

    free(rs->msg_buffer);
    rs->msg_buffer = new_buf;
    rs->msg_buffer_cap = new_cap;
}

static int frame_payload_len(Frame* frame) {
    if (frame->remaining_msg_bytes == 0) {
        return (int)strnlen(frame->data, FRAME_PAYLOAD_SIZE) + 1; // include '\0'
    }
    return FRAME_PAYLOAD_SIZE;
}

static Frame* make_ack_frame(uint8_t src_id, uint8_t dst_id, uint8_t ack_num) {
    Frame* ack = calloc(1, sizeof(Frame));
    assert(ack != NULL);

    ack->remaining_msg_bytes = 0;
    ack->dst_id = dst_id;
    ack->src_id = src_id;
    ack->seq_num = 0;
    ack->is_ack = 1;
    ack->ack_num = ack_num;

    set_frame_crc(ack);
    return ack;
}

static void send_cumulative_ack(Host* host, uint8_t sender_id, uint8_t ack_num) {
    Frame* ack = make_ack_frame((uint8_t)host->id, sender_id, ack_num);
    ll_append_node(&host->outgoing_frames_head, ack);
}

static void deliver_frame_to_msg_buffer(RecvSenderState* rs, Frame* frame) {
    int payload_len = frame_payload_len(frame);
    ensure_msg_buffer_capacity(rs, payload_len);
    memcpy(rs->msg_buffer + rs->msg_buffer_len, frame->data, payload_len);
    rs->msg_buffer_len += payload_len;
}

static void maybe_finish_message_and_print(Host* host,
                                           RecvSenderState* rs,
                                           Frame* frame) {
    if (frame->remaining_msg_bytes == 0) {
        printf("<RECV_%d>:[%s]\n", host->id, rs->msg_buffer);
        fflush(stdout);

        memset(rs->msg_buffer, 0, rs->msg_buffer_cap);
        rs->msg_buffer_len = 0;
    }
}

void handle_incoming_frames(Host* host) {
    int qlen = ll_get_length(host->incoming_frames_head);

    for (int i = 0; i < qlen; i++) {
        LLnode* node = ll_pop_node(&host->incoming_frames_head);
        if (node == NULL) {
            break;
        }

        Frame* inframe = (Frame*) node->value;
        free(node);

        /* leave ACKs for sender-side ACK handling */
        if (inframe->is_ack == 1) {
            ll_append_node(&host->incoming_frames_head, inframe);
            continue;
        }

        uint8_t sender_id = inframe->src_id;
        
        /* validate sender_id and dst_id before using them */
        if (sender_id >= glb_num_hosts || inframe->dst_id >= glb_num_hosts) {
            free(inframe);
            continue;
        }

        RecvSenderState* rs = &host->recv_states[sender_id];
        uint8_t seq = inframe->seq_num;

        if (frame_is_corrupted(inframe)) {
            send_cumulative_ack(host, sender_id, (uint8_t)(rs->expected_seq_num - 1));
            free(inframe);
            continue;
        }

        /* expected in-order frame */
        if (seq == rs->expected_seq_num) {
            deliver_frame_to_msg_buffer(rs, inframe);
            maybe_finish_message_and_print(host, rs, inframe);
            rs->expected_seq_num =
                (uint8_t)((rs->expected_seq_num + 1) % (MAX_SEQ_NUM + 1));
            free(inframe);

            /* flush buffered consecutive frames */
            while (1) {
                int advanced = 0;

                for (int j = 0; j < glb_sysconfig.window_size; j++) {
                    Frame* bf = rs->frame_buffer[j];
                    if (bf != NULL && bf->seq_num == rs->expected_seq_num) {
                        rs->frame_buffer[j] = NULL;

                        deliver_frame_to_msg_buffer(rs, bf);
                        maybe_finish_message_and_print(host, rs, bf);
                        rs->expected_seq_num =
                            (uint8_t)((rs->expected_seq_num + 1) % (MAX_SEQ_NUM + 1));

                        free(bf);
                        advanced = 1;
                        break;
                    }
                }

                if (!advanced) {
                    break;
                }
            }

            send_cumulative_ack(host, sender_id, (uint8_t)(rs->expected_seq_num - 1));
            continue;
        }

        /* valid out-of-order frame inside receive window */
        if (seq_in_receive_window(rs->expected_seq_num, seq)) {
            int already_buffered = 0;

            for (int j = 0; j < glb_sysconfig.window_size; j++) {
                if (rs->frame_buffer[j] != NULL &&
                    rs->frame_buffer[j]->seq_num == seq) {
                    already_buffered = 1;
                    break;
                }
            }

            if (!already_buffered) {
                for (int j = 0; j < glb_sysconfig.window_size; j++) {
                    if (rs->frame_buffer[j] == NULL) {
                        rs->frame_buffer[j] = inframe;
                        inframe = NULL;
                        break;
                    }
                }
            }

            send_cumulative_ack(host, sender_id, (uint8_t)(rs->expected_seq_num - 1));

            if (inframe != NULL) {
                free(inframe);
            }
            continue;
        }

        /* duplicate / old / outside window */
        send_cumulative_ack(host, sender_id, (uint8_t)(rs->expected_seq_num - 1));
        free(inframe);
    }
}

void run_receivers() {
    int receiver_order[glb_num_hosts];
    get_rand_seq(glb_num_hosts, receiver_order);

    for (int i = 0; i < glb_num_hosts; i++) {
        int receiver_id = receiver_order[i];
        Host* host = &glb_hosts_array[receiver_id];
        handle_incoming_frames(host);
    }
}