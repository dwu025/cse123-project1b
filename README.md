```
  🔱  T R I T O N T A L K  —  S L I D I N G   W I N D O W   T C P  🔱

     SENDER (HOST A)                          RECEIVER (HOST B)
    .-----------.                              .-----------.
    |  .-----. |    [SEQ 0]─────────────────> |  .-----. |
    |  |     | |    [SEQ 1]─────────────────> |  |     | |
    |  | >_  | |    [SEQ 2]─────────────────> |  | >_  | |
    |  |     | |    [SEQ 3]─────────────────> |  |     | |
    |  '-----' | <─────────────────[ACK 4]    |  '-----' |
    |    🔱    |                              |    🔱    |
    '-----------'   window: [0][1][2][3]      '-----------'
         |||          ^^ 4 in-flight ^^            |||
        _|||_                                     _|||_
       [_____]                                   [_____]
        HOST A                                    HOST B
```


# TritonTalk

A simulated Ethernet switch with reliable transport — hosts send and receive framed messages through a virtual switch with configurable corruption, window sizing, and congestion control.

---

## Project Info

| Field | Value |
|-------|-------|
| **Name** | Di Wu |
| **PID**  | A18550235 |

---

## Design Overview

This implementation extends the provided TritonTalk host logic with a reliable
transport protocol using:

- **Sliding window transmission**
- **Selective retransmission**
- **Cumulative acknowledgments**
- **CRC-8 error detection**
- **In-order reassembly at the receiver**

### Frame Format

Each frame contains:

- `remaining_msg_bytes`: number of bytes still left after this frame
- `dst_id`: destination host id
- `src_id`: source host id
- `seq_num`: sequence number
- `is_ack`: whether the frame is a data frame or ACK frame
- `ack_num`: cumulative ACK number
- `data[]`: payload bytes
- `crc8`: CRC-8 checksum

The frame is kept within the required `MAX_FRAME_SIZE = 64` bytes.

### Sender Logic

The sender performs the following steps:

1. Read a command from `input_cmdlist_head`
2. Fragment the message into frames of size at most `FRAME_PAYLOAD_SIZE`
3. Assign sequence numbers to frames
4. Compute CRC-8 for each outgoing frame
5. Append frames to `buffered_outframes_head`
6. Move frames into the send window when slots are available
7. Send copies of frames to `outgoing_frames_head`
8. Start a timeout for each sent frame
9. Retransmit only timed-out frames
10. Process cumulative ACKs and free acknowledged window slots

### Receiver Logic

The receiver performs the following steps:

1. Read incoming frames from `incoming_frames_head`
2. Ignore ACK frames in receiver logic
3. Verify CRC-8 and drop corrupted frames
4. Accept in-order frames immediately
5. Buffer valid out-of-order frames within the receive window
6. Deliver buffered frames once missing earlier frames arrive
7. Reassemble the original message in order
8. Send cumulative ACKs for the highest contiguous sequence received
9. Print the completed message only once all required frames have arrived

### Handling Multiple Senders

A sender communicates with only one receiver at a time, but each receiver may
receive frames from multiple senders. To support this, the host maintains
separate receiver state per sender, including:

- expected sequence number
- out-of-order frame buffer
- message reassembly buffer

---

## Major Functions

### `host.c`
- `init_host(...)`
  - Initializes send window, timeout state, sender-side sequence tracking,
    and per-sender receiver state.

- `run_hosts()`
  - Executes sender logic, transmits data frames, runs receiver logic,
    and transmits ACK frames.

### `sender.c`
- `handle_input_cmds(...)`
  - Fragments messages into frames, assigns sequence numbers, computes CRC,
    and buffers frames for sending.

- `handle_incoming_acks(...)`
  - Processes valid ACK frames and applies cumulative ACK logic to slide the
    sender window.

- `handle_timedout_frames(...)`
  - Marks expired send-window frames for retransmission.

- `handle_outgoing_frames(...)`
  - Sends new frames in empty window slots and retransmits timed-out frames.

- `host_get_next_expiring_timeval(...)`
  - Finds the earliest pending timeout among outstanding frames.

### `receiver.c`
- `handle_incoming_frames(...)`
  - Validates CRC, buffers out-of-order frames, delivers in-order frames,
    sends cumulative ACKs, and reassembles messages.

- `make_ack_frame(...)`
  - Creates an ACK frame and computes its CRC.

- `send_cumulative_ack(...)`
  - Enqueues an ACK for transmission back to the sender.

---

## Running

> Requires Docker installed on your machine. Builds a clean Ubuntu 22.04
> container and mounts the current directory — no local dependencies needed.

If you prefer to develop entirely in the terminal, you can use
`./dockerrun.sh` to run any command inside the Docker container. For example:

```bash
./dockerrun.sh make
./dockerrun.sh ./tritontalk test_suite/basic.cfg
./dockerrun.sh ./tester.sh

## Project Info

| Field | Value |
|-------|-------|
| **Name** | |
| **PID**  | |

---

## Running

> Requires Docker installed on your machine. Builds a clean Ubuntu 22.04 container and mounts the current
> directory — no local dependencies needed.

If you prefer to develop entirely in the terminal (with VIM no IDE required), you can use
`./dockerrun.sh` to run any command inside the Docker container. For example:

```bash
./dockerrun.sh make                                  # compile the project
./dockerrun.sh ./tritontalk test_suite/basic.cfg     # run tritontalk directly
./dockerrun.sh ./tester.sh                           # run the test suite
```

Alternatively, you can develop and run the project inside **VS Code** using the
Dev Container setup described in the project description.

---

## Testing

Test cases live in `test_suite/test{1,2,3}/`. Each test compares `stdout.txt`
against `exp_out.txt`. CSV diagnostics are written to `csv_files/`.

---

## Config Files

| File                      | Description                 |
|---------------------------|-----------------------------|
| `test_suite/basic.cfg`    | Basic 2-host setup          |
| `test_suite/cc_basic.cfg` | Congestion control baseline |
| `test_suite/sw4.cfg`      | 4-port switch topology      |
