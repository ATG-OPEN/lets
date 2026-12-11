#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 ATG
# The answers some sentences must get (README). sh answers.sh NN_HOST MODEL
host=$1 model=$2 bad=0 n=0
w=$(mktemp -d)/nn.w
check() {
	for mode in ram work; do
		if [ $mode = ram ]; then got=$("$host" "$model" "$1"); else got=$("$host" -w "$w" "$model" "$1"); fi
		n=$((n + 1))
		[ "$got" = "$2" ] || { bad=$((bad + 1)); echo "WRONG ($mode): '$1'"; echo "   got:  $got"; echo "   want: $2"; }
	done
}
check "turn led1 on"                                   "on led1"
check "give me voltage"                                "get voltage"
check "if voltage is higher than 5V turn off led"      "off led if voltage > 5"
check "set ch3 limit to 6.5 A"                         "set ch3_limit 6.5"
check "blink relay 2 for 500 ms"                       "pulse relay2 for 500"
check "switch the fan on when it is over 30 C"         "on fan if @C > 30"
check "what can you control"                           "list"
check "tell me a joke"                                 "unknown"
check "Turn OFF the pump"                              "off pump"
check "toggle ind2"                                    "toggle ind2"
check "what is the input voltage"                      "get input_voltage"
check "turn the heater on when temperature drops below 18 degrees" "on heater if temperature < 18"
check "pulse cam-1 for 2 s"                            "pulse cam-1 for 2000"
check "set fan to 50%"                                 "set fan 50"
check "when current exceeds 2 A switch off pump"       "off pump if current > 2"
check "please switch on the water pump"                "on water_pump"
check "led3 off"                                       "off led3"
check "how much current"                               "get current"
check "shut down bolagu7"                              "off bolagu7"
check "toggle pp1 ten times"                           "toggle pp1 x 10"
check "toggle pp1 10 times"                            "toggle pp1 x 10"
check "blink led2 3 times"                             "pulse led2 x 3"
check "check pp1 and put inverse on pp2"               "inverse pp2 pp1"
check "make pp2 follow pp1"                            "follow pp2 pp1"
check "turn off the pump in 5 minutes"                 "off pump after 300000"
check "turn pp2 off if pp1 is on"                      "off pp2 if pp1 = 1"
check "cancel all rules"                               "cancel"
check "set channel 2 limit to 6.5 A"                   "set channel2_limit 6.5"
check "if vin < 22.5 then turn off ch4"                "off ch4 if vin < 22.5"
check "set heater to 500 mV"                           "set heater 0.5"
check ""                                               "unknown"
# names as the nodes' descriptions say them (/cfg/nodes; 2026-12-11: "do it for me")
check "turn off port power"                            "off port_power"
check "turn on port power 2"                           "on port_power2"
check "kill port power"                                "off port_power"
check "disable the port power"                         "off port_power"
check "is input 3 on"                                  "get input3"
check "turn everything off"                            "off everything"
check "turn off digital output 7"                      "off digital_output7"
check "turn the status led on"                         "on status_led"
check "cut the main power"                             "off main_power"
check "turn off the link led 3"                        "off link_led3"
echo "answers: $((n - bad)) of $n right"
[ $bad -eq 0 ]
