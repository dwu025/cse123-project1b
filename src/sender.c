#include "host.h"
#include <assert.h>
#include "switch.h"

static Frame* clone_frame(Frame* src) {
    Frame* dst = malloc(sizeof(Frame));
    assert(dst != NULL);
    memcpy(dst, src, sizeof(Frame));
    return dst;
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

static int frame_is_corrupted(Frame* frame) {
    uint8_t received_crc = frame->crc8;
    frame->crc8 = 0;

    char* buf = convert_frame_to_char(frame);
    uint8_t computed_crc = compute_crc8(buf);
    free(buf);

    frame->crc8 = received_crc;
    return (computed_crc != received_crc);
}

static void free_window_slot(struct send_window_slot* slot) {
    if (slot->frame != NULL) {
        free(slot->frame);
        slot->frame = NULL;
    }
    if (slot->timeout != NULL) {
        free(slot->timeout);
        slot->timeout = NULL;
    }
}

struct timeval* host_get_next_expiring_timeval(Host* host) {
    struct timeval* earliest = NULL;

    for (int i = 0; i < glb_sysconfig.window_size; i++) {
        if (host->send_window[i].frame != NULL &&
            host->send_window[i].timeout != NULL) {
            if (earliest == NULL ||
                timeval_usecdiff(host->send_window[i].timeout, earliest) > 0) {
                earliest = host->send_window[i].timeout;
            }
        }
    }

    return earliest;
}

static int outstanding_for_dst(Host* host, uint8_t dst_id) {
    int cnt = 0;
    for (int i = 0; i < glb_sysconfig.window_size; i++) {
        if (host->send_window[i].frame != NULL &&
            host->send_window[i].frame->dst_id == dst_id) {
            cnt++;
        }
    }
    return cnt;
}

static int cwnd_allows_send(Host* host, uint8_t dst_id) {
    int allowed = (int)floor(host->cc[dst_id].cwnd);
    if (allowed < 1) allowed = 1;
    return outstanding_for_dst(host, dst_id) < allowed;
}

static void retransmit_seq_if_present(Host* host, uint8_t dst_id, uint8_t seq_num,
                                      struct timeval curr_timeval) {
    for (int i = 0; i < glb_sysconfig.window_size; i++) {
        Frame* wf = host->send_window[i].frame;
        if (wf == NULL) continue;
        if (wf->dst_id != dst_id || wf->seq_num != seq_num) continue;

        Frame* retrans_copy = clone_frame(wf);
        ll_append_node(&host->outgoing_frames_head, retrans_copy);

        if (host->send_window[i].timeout != NULL) {
            free(host->send_window[i].timeout);
        }
        host->send_window[i].timeout = malloc(sizeof(struct timeval));
        assert(host->send_window[i].timeout != NULL);
        memcpy(host->send_window[i].timeout, &curr_timeval, sizeof(struct timeval));
        timeval_usecplus(host->send_window[i].timeout, TIMEOUT_INTERVAL_USEC);
        return;
    }
}

void handle_incoming_acks(Host* host, struct timeval curr_timeval) {
    uint8_t num_acks_received[glb_num_hosts]; 
    memset(num_acks_received, 0, glb_num_hosts); 

    uint8_t num_dup_acks_for_this_rtt[glb_num_hosts];     //PA1b
    memset(num_dup_acks_for_this_rtt, 0, glb_num_hosts); 

    int qlen = ll_get_length(host->incoming_frames_head);
    for (int i = 0; i < qlen; i++) {
        LLnode* node = ll_pop_node(&host->incoming_frames_head);
        if (node == NULL) {
            break;
        }

        Frame* inframe = (Frame*) node->value;
        free(node);

        if (inframe->is_ack == 0) {
            ll_append_node(&host->incoming_frames_head, inframe);
            continue;
        }

        if (frame_is_corrupted(inframe)) {
            free(inframe);
            continue;
        }

        uint8_t recv_id = inframe->src_id;
        uint8_t ack_num = inframe->ack_num;
        int acked_any = 0;

        for (int j = 0; j < glb_sysconfig.window_size; j++) {
            Frame* wf = host->send_window[j].frame;
            if (wf == NULL) continue;
            if (wf->dst_id != recv_id) continue;

            /* cumulative ACK: free every outstanding frame up through ack_num */
            if (seq_num_diff(wf->seq_num, ack_num) >= 0) {
                free_window_slot(&host->send_window[j]);
                acked_any = 1;
            }
        }

        if (acked_any) {
            num_acks_received[recv_id] += 1;

            if (host->cc[recv_id].state == cc_FRFT) {
                host->cc[recv_id].cwnd = host->cc[recv_id].ssthresh;
                host->cc[recv_id].state = cc_AIMD;
            } else if (host->cc[recv_id].cwnd <= host->cc[recv_id].ssthresh) {
                host->cc[recv_id].cwnd += 1.0;
                host->cc[recv_id].state = cc_SS;
            } else {
                host->cc[recv_id].cwnd += 1.0 / host->cc[recv_id].cwnd;
                host->cc[recv_id].state = cc_AIMD;
            }
            host->cc[recv_id].dup_acks = 0;
        } else {
            num_dup_acks_for_this_rtt[recv_id] += 1;
            host->cc[recv_id].dup_acks += 1;

            if (host->cc[recv_id].dup_acks == 3) {
                host->cc[recv_id].ssthresh =
                    max_double(host->cc[recv_id].cwnd / 2.0, 2.0);
                host->cc[recv_id].cwnd = host->cc[recv_id].ssthresh + 3.0;
                host->cc[recv_id].state = cc_FRFT;
                retransmit_seq_if_present(host, recv_id, (uint8_t)(ack_num + 1), curr_timeval);
            } else if (host->cc[recv_id].dup_acks > 3) {
                host->cc[recv_id].cwnd += 1.0;
                host->cc[recv_id].state = cc_FRFT;
            }
        }

        free(inframe);
    }

    if (host->id == glb_sysconfig.host_send_cc_id) {
        fprintf(cc_diagnostics,"%d,%d,%d,",
                host->round_trip_num,
                num_acks_received[glb_sysconfig.host_recv_cc_id],
                num_dup_acks_for_this_rtt[glb_sysconfig.host_recv_cc_id]); 
    }
}

void handle_input_cmds(Host* host, struct timeval curr_timeval) {
    (void) curr_timeval;

    int input_cmd_length = ll_get_length(host->input_cmdlist_head);

    while (input_cmd_length > 0) {
        LLnode* ll_input_cmd_node = ll_pop_node(&host->input_cmdlist_head);
        input_cmd_length = ll_get_length(host->input_cmdlist_head);

        Cmd* outgoing_cmd = (Cmd*) ll_input_cmd_node->value;
        free(ll_input_cmd_node);
 
        int msg_length = (int)strlen(outgoing_cmd->message) + 1; // include '\0'
        int offset = 0;

        while (offset < msg_length) {
            int chunk_len = min(FRAME_PAYLOAD_SIZE, msg_length - offset);

            Frame* outgoing_frame = calloc(1, sizeof(Frame));
            assert(outgoing_frame != NULL);

            outgoing_frame->remaining_msg_bytes =
                (uint16_t)(msg_length - offset - chunk_len);
            outgoing_frame->dst_id = (uint8_t) outgoing_cmd->dst_id;
            outgoing_frame->src_id = (uint8_t) outgoing_cmd->src_id;
            outgoing_frame->seq_num =
                host->send_states[outgoing_cmd->dst_id].next_seq_num;

            host->send_states[outgoing_cmd->dst_id].next_seq_num =
                (uint8_t)((host->send_states[outgoing_cmd->dst_id].next_seq_num + 1) % (MAX_SEQ_NUM + 1));

            outgoing_frame->is_ack = 0;
            outgoing_frame->ack_num = 0;

            memcpy(outgoing_frame->data,
                   outgoing_cmd->message + offset,
                   chunk_len);

            set_frame_crc(outgoing_frame);
            ll_append_node(&host->buffered_outframes_head, outgoing_frame);

            offset += chunk_len;
        }

        free(outgoing_cmd->message);
        free(outgoing_cmd);
    }
}

void handle_timedout_frames(Host* host, struct timeval curr_timeval) {
    int timeout_seen[glb_num_hosts];
    memset(timeout_seen, 0, sizeof(timeout_seen));
    int any_timeout = 0;

    for (int i = 0; i < glb_sysconfig.window_size; i++) {
        if (host->send_window[i].frame != NULL &&
            host->send_window[i].timeout != NULL) {
            if (timeval_usecdiff(&curr_timeval, host->send_window[i].timeout) <= 0) {
                uint8_t dst_id = host->send_window[i].frame->dst_id;
                free(host->send_window[i].timeout);
                host->send_window[i].timeout = NULL;
                timeout_seen[dst_id] = 1;
                any_timeout = 1;
            }
        }
    }

    for (int i = 0; i < glb_num_hosts; i++) {
        if (timeout_seen[i]) {
            host->cc[i].ssthresh = host->cc[i].cwnd / 2.0;
            host->cc[i].cwnd = 1.0;
            host->cc[i].dup_acks = 0;
            host->cc[i].state = cc_SS;
        }
    }

    if (any_timeout) {
        for (int j = 0; j < glb_sysconfig.window_size; j++) {
            if (host->send_window[j].frame != NULL &&
                host->send_window[j].timeout != NULL) {
                free(host->send_window[j].timeout);
                host->send_window[j].timeout = NULL;
            }
        }
    }
}

void handle_outgoing_frames(Host* host, struct timeval curr_timeval) {
    long additional_ts = 0; 
    uint8_t retrans_queued[glb_num_hosts];
    memset(retrans_queued, 0, sizeof(retrans_queued));

    if (timeval_usecdiff(&curr_timeval, host->latest_timeout) > 0) {
        memcpy(&curr_timeval, host->latest_timeout, sizeof(struct timeval)); 
    }

    /* retransmit timed-out frames */
    for (int i = 0; i < glb_sysconfig.window_size; i++) {
        if (host->send_window[i].frame != NULL && host->send_window[i].timeout == NULL) {
            uint8_t dst_id = host->send_window[i].frame->dst_id;
            int allowed = (int)floor(host->cc[dst_id].cwnd);
            if (allowed < 1) allowed = 1;
            if (retrans_queued[dst_id] >= allowed) {
                continue;
            }
            Frame* retrans_copy = clone_frame(host->send_window[i].frame);
            ll_append_node(&host->outgoing_frames_head, retrans_copy);

            struct timeval* next_timeout = malloc(sizeof(struct timeval));
            assert(next_timeout != NULL);
            memcpy(next_timeout, &curr_timeval, sizeof(struct timeval));
            timeval_usecplus(next_timeout, TIMEOUT_INTERVAL_USEC + additional_ts);
            additional_ts += 10000; // 10ms offset
            host->send_window[i].timeout = next_timeout;
            retrans_queued[dst_id] += 1;
        }
    }

    /* send new frames into empty window slots */
    for (int i = 0;
        i < glb_sysconfig.window_size &&
         ll_get_length(host->buffered_outframes_head) > 0;
         i++) {
        if (host->send_window[i].frame == NULL) {
            Frame* peek = ll_peek_node(host->buffered_outframes_head);
            if (peek == NULL || !cwnd_allows_send(host, peek->dst_id)) {
                continue;
            }
            LLnode* ll_outframe_node = ll_pop_node(&host->buffered_outframes_head);
            Frame* outgoing_frame = (Frame*) ll_outframe_node->value;

            host->send_window[i].frame = outgoing_frame;

            struct timeval* next_timeout = malloc(sizeof(struct timeval));
            assert(next_timeout != NULL);
            memcpy(next_timeout, &curr_timeval, sizeof(struct timeval));
            timeval_usecplus(next_timeout, TIMEOUT_INTERVAL_USEC + additional_ts);
            additional_ts += 10000; // 10ms offset
            host->send_window[i].timeout = next_timeout;

            Frame* outbound_copy = clone_frame(outgoing_frame);
            ll_append_node(&host->outgoing_frames_head, outbound_copy);

            free(ll_outframe_node);
        }
    }

    memcpy(host->latest_timeout, &curr_timeval, sizeof(struct timeval)); 
    timeval_usecplus(host->latest_timeout, additional_ts);
}

// WE HIGHLY RECOMMEND TO NOT MODIFY THIS FUNCTION
void run_senders() {
    int sender_order[glb_num_hosts]; 
    get_rand_seq(glb_num_hosts, sender_order); 

    for (int i = 0; i < glb_num_hosts; i++) {
        int sender_id = sender_order[i]; 
        struct timeval curr_timeval;

        gettimeofday(&curr_timeval, NULL);

        Host* host = &glb_hosts_array[sender_id]; 

        int input_cmd_length = ll_get_length(host->input_cmdlist_head);
        int inframe_queue_length = ll_get_length(host->incoming_frames_head);
        struct timeval* next_timeout = host_get_next_expiring_timeval(host); 
        
        int incoming_frames_cmds = (input_cmd_length != 0) | (inframe_queue_length != 0); 
        long reached_timeout = (next_timeout != NULL) && (timeval_usecdiff(&curr_timeval, next_timeout) <= 0);

        host->awaiting_ack = 0; 
        host->active = 0; 
        host->csv_out = 0; 

        if (incoming_frames_cmds || reached_timeout) {
            host->round_trip_num += 1; 
            host->csv_out = 1; 
            
            handle_input_cmds(host, curr_timeval); 
            handle_incoming_acks(host, curr_timeval);
            handle_timedout_frames(host, curr_timeval);
            handle_outgoing_frames(host, curr_timeval); 
        }

        for (int j = 0; j < glb_sysconfig.window_size; j++) {
            if (host->send_window[j].frame != NULL) {
                host->awaiting_ack = 1; 
                break; 
            }
        }

        if (host->awaiting_ack || ll_get_length(host->buffered_outframes_head) > 0) {
            host->active = 1; 
        }
    }
}
