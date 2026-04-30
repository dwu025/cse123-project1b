#include "host.h"
#include "sender.h"
#include "receiver.h"
#include "switch.h"
#include <assert.h>

void init_host(Host* host, int id) {
    host->id = id;
    host->active = 0; 
    host->awaiting_ack = 0; 
    host->round_trip_num = 0; 
    host->csv_out = 0; 
    
    host->input_cmdlist_head = NULL;
    host->incoming_frames_head = NULL; 
    host->buffered_outframes_head = NULL; 
    host->outgoing_frames_head = NULL; 

    host->send_window = calloc(glb_sysconfig.window_size, sizeof(struct send_window_slot)); 
    assert(host->send_window != NULL);
    for (int i = 0; i < glb_sysconfig.window_size; i++) {
        host->send_window[i].frame = NULL;
        host->send_window[i].timeout = NULL;
    }

    host->latest_timeout = malloc(sizeof(struct timeval));
    assert(host->latest_timeout != NULL);
    gettimeofday(host->latest_timeout, NULL);

    host->send_states = calloc(glb_num_hosts, sizeof(SendDstState));
    assert(host->send_states != NULL);
    for (int i = 0; i < glb_num_hosts; i++) {
        host->send_states[i].next_seq_num = 0;
    }

    host->recv_states = calloc(glb_num_hosts, sizeof(RecvSenderState));
    assert(host->recv_states != NULL);
    for (int i = 0; i < glb_num_hosts; i++) {
        host->recv_states[i].expected_seq_num = 0;

        host->recv_states[i].frame_buffer =
            calloc(glb_sysconfig.window_size, sizeof(Frame*));
        assert(host->recv_states[i].frame_buffer != NULL);
        for (int j = 0; j < glb_sysconfig.window_size; j++) {
            host->recv_states[i].frame_buffer[j] = NULL;
        }

        host->recv_states[i].msg_buffer_cap = 1024;
        host->recv_states[i].msg_buffer =
            calloc(host->recv_states[i].msg_buffer_cap, sizeof(char));
        assert(host->recv_states[i].msg_buffer != NULL);
        host->recv_states[i].msg_buffer_len = 0;
    }

    // *********** PA1b ONLY ***********
    host->cc = calloc(glb_num_hosts, sizeof(CongestionControl));
    assert(host->cc != NULL);
    for (int i = 0; i < glb_num_hosts; i++) {
        host->cc[i].cwnd = 1.0; 
        host->cc[i].ssthresh = (double)glb_sysconfig.window_size; 
        host->cc[i].dup_acks = 0; 
        host->cc[i].state = cc_SS; 
    }
}

void run_hosts() {
    run_senders(); 
    send_data_frames(); 
    run_receivers(); 
    send_ack_frames(); 
}