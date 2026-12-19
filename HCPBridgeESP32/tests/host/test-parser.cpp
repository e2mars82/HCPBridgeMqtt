#include "Arduino.h"
#define ARDUINOJSON_ENABLE_ARDUINO_STRING 1
#define ARDUINOJSON_ENABLE_ARDUINO_STREAM 0
#define ARDUINOJSON_ENABLE_ARDUINO_PRINT 0
#define ARDUINOJSON_ENABLE_PROGMEM 0
#include "../../src/flow_values.h"
#include <fstream>
#include <sstream>
#include <iostream>
int main(int argc,char**argv){std::ifstream file(argv[1]);std::stringstream input;input<<file.rdbuf();JsonDocument doc;String error;if(!FlowValues::parseWin(String(input.str()),doc,error)){std::cerr<<error<<"\n";return 1;}serializeJson(doc,std::cout);std::cout<<"\n";if(doc["ps"][0]!="9"||doc["cl"].size()!=3||doc["ds"][0]!="WLED Example")return 2;return 0;}
