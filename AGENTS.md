## This project is meant to allow someone to use an ESP32-P4-WIFI6-DB-U dev board and an ov5647 camera as a rover host for a MRR (multi roomba rover) rover, either as a standalone rover with continuous servo wheel motors, or using a create 2 roomba as it's platform like a classic roomba rover.
this dev board has a lot of built in hardware, including audio hardware and h264 video encoding. be sure to make use of them, and make use of the MRR rover management interface, accessory protocol, and all basic rover features. This is expected to be a full replacement for official roverd.

- ALWAYS refer to this source of truth document for the rover <-> MRR server communication protocol, it updates often: https://raw.githubusercontent.com/legop3/MultiRoombaRover/refs/heads/main/docs/rover-protocol.md
- This is the MRR master repo, this is what we are making this for: https://github.com/legop3/MultiRoombaRover
- NEVER edit the MultiRoombaRover repository.
- A MRR testing server is available at 192.168.0.85
  - ssh login: 
    - user: daniel
    - password: w