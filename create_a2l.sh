xcpclient --offline --udp --dest-addr 192.168.0.154 --elf .pio/build/lilygo-t-display-s3/firmware.elf --elf-unit-filter pressure_monitor --a2l pressure_monitor.a2l --embed-aml  --default-event=slowTask

cp pressure_monitor.a2l CANape/

xcpclient --udp --dest-addr 192.168.0.154 --a2l pressure_monitor.a2l  --list-mea .

