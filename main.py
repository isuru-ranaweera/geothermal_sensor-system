import os
import glob
import time
import math
import json
import threading
from datetime import datetime

import paho.mqtt.client as mqtt
from influxdb_client import InfluxDBClient, Point
from influxdb_client.client.write_api import SYNCHRONOUS

#for grafana port 3000
INFLUXDB_URL = "http://10.80.2.131:8086"
INFLUXDB_TOKEN = "IjzU5ExwpZ3zjqEi2Ga-QSzMUjn8Lx6NsvBmXCj1BXjsaEYtKS8I52HqwuutKMpDiPp7SG6H3i8nRLeYrmuUzw=="
INFLUXDB_ORG = "lab"
INFLUXDB_BUCKET = "sensors"

client = InfluxDBClient(
    url=INFLUXDB_URL,
    token=INFLUXDB_TOKEN,
    org=INFLUXDB_ORG
)
write_api = client.write_api(write_options=SYNCHRONOUS)


MQTT_BROKER = "10.3.141.1"
MQTT_PORT = 1883
MQTT_TOPIC = "sensors/xiao_s3/state"


def read_all_temperatures():
    base_dir = "/sys/bus/w1/devices/"
    device_folders = sorted(glob.glob(base_dir + "28*"))
    temps = {}
    for i, folder in enumerate(device_folders):
        try:
            with open(os.path.join(folder, "w1_slave"), "r") as f:
                lines = f.readlines()
                if lines[0].strip().endswith("YES"):
                    t_pos = lines[1].find("t=")
                    if t_pos != -1:
                        temp_c = float(lines[1][t_pos + 2:]) / 1000.0
                        temps[f"temperature_{i+1}"] = round(temp_c, 2)
        except:
            temps[f"temperature_{i+1}"] = math.nan

    for i in range(1, 5):
        temps.setdefault(f"temperature_{i}", math.nan)
    return temps


def on_message(client, userdata, msg):
    try:
        payload = json.loads(msg.payload.decode("utf-8"))

        esp_data = {
            "current_1": float(payload.get("current_1", math.nan)),
            "current_2": float(payload.get("current_2", math.nan)),
            "vibration_1": float(payload.get("vibration_1", math.nan)),
            "vibration_2": float(payload.get("vibration_2", math.nan)),
        }

        temps = read_all_temperatures()
        timestamp = datetime.utcnow()

        point = Point("sensor_data").time(timestamp)
        for key, value in {**temps, **esp_data}.items():
            point.field(key, value)

        write_api.write(bucket=INFLUXDB_BUCKET, record=point)

        print(f"[{timestamp}] Logged to InfluxDB:")
        print(f"  Temperatures: {temps}")
        print(f"  ESP Data:     {esp_data}")

    except Exception as e:
        print("MQTT message error:", e)

def on_disconnect(client, userdata, rc):
    print("MQTT disconnected. Reconnecting...")
    try:
        client.reconnect()
        print("Reconnected successfully.")
    except Exception as e:
        print("Reconnect failed:", e)

def on_connect(client, userdata, flags, rc):
    if rc == 0:
        print("Connected to MQTT broker.")
        client.subscribe(MQTT_TOPIC)
        print(f"Subscribed to topic: {MQTT_TOPIC}")
    else:
        print(f"Failed to connect with code {rc}")

def main():
    mqtt_client = mqtt.Client()
    mqtt_client.on_connect = on_connect
    mqtt_client.on_message = on_message
    mqtt_client.on_disconnect = on_disconnect
    mqtt_client.connect(MQTT_BROKER, MQTT_PORT)
    mqtt_client.subscribe(MQTT_TOPIC)
    mqtt_client.loop_start()

    print(f"MQTT subscribed to topic '{MQTT_TOPIC}' on broker {MQTT_BROKER}")
    try:
        while True:
            time.sleep(1)
    except KeyboardInterrupt:
        mqtt_client.loop_stop()
        print("\nStopped by user.")

if __name__ == "__main__":
    main()