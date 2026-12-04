/*
 * WebController.cpp
 *
 *  Created on: 18 dec. 2015
 *      Author: parhansson
 */

#include "WebController.h"
#include <algorithm>
#include <ctype.h>
#include <dirent.h>
#include <set>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <vector>
#include "json.h"
#include "utils.h"

//Emits json resonse
#define EMIT_RESPONSE_PARAM(fmt,...) w += json_emit(gp_response+w, MAX_RESPONSE-w, fmt, ##__VA_ARGS__);
#define EMIT_RESPONSE(fmt, ...) int w = 0; w = json_emit(gp_response+w, MAX_RESPONSE, "{ s: s, s: s, s: ", "api", object,"func",func, "params"); \
    EMIT_RESPONSE_PARAM(fmt,##__VA_ARGS__)  \
    w += json_emit(gp_response+w, MAX_RESPONSE-w, ", s: i }", "ret",ret);

//Check function signature
#define FUNC_SIGP(name, nr_of_params) !strcmp(name,func) && params == nr_of_params

static const char CB_NAMES[][24] = {"STATUS", "COMPLETE", "ERR_MSG", "CONSOLE",
    "USER", "USER_M_CODE", "MESSAGEBOX" };

/*
//Used for debugging.
static const char ACTION_NAMES[][32] = { "M_Action_None", "M_Action_Setbit", "M_Action_SetTwoBits",
      "M_Action_DAC", "M_Action_Program", "M_Action_Program_wait", "M_Action_Program_wait_sync",
      "M_Action_Program_PC", "M_Action_Callback", "M_Action_Waitbit", "UNAVAILABLE" };
*/

WebController::WebController(CGCodeInterpreter *interpreter, mg_server *serv)
:KmxController(interpreter) {
  server = serv;
  initAllowedOrigins();
}

WebController::~WebController() {

}

static const char *DEFAULT_PWA_ORIGIN = "https://parhansson.github.io";

void WebController::initAllowedOrigins() {
  allowedOrigins.clear();
  allowAnyOrigin = false;
  const char *env = getenv("KMX_ALLOWED_ORIGINS");
  if (!env) {
    allowedOrigins.push_back(DEFAULT_PWA_ORIGIN);
    fprintf(stderr,
            "WARNING: KMX_ALLOWED_ORIGINS is not set; allowing default PWA origin %s "
            "(set KMX_ALLOWED_ORIGINS=none to restrict to same-origin only).\n",
            DEFAULT_PWA_ORIGIN);
    return;
  }
  if (!env[0]) {
    return;
  }
  std::string list(env);
  size_t pos = 0;
  while (pos <= list.size()) {
    size_t comma = list.find(',', pos);
    std::string entry = (comma == std::string::npos)
        ? list.substr(pos)
        : list.substr(pos, comma - pos);
    size_t start = 0;
    while (start < entry.size() && isspace((unsigned char)entry[start])) {
      start++;
    }
    size_t end = entry.size();
    while (end > start && isspace((unsigned char)entry[end - 1])) {
      end--;
    }
    if (end > start) {
      std::string trimmed = entry.substr(start, end - start);
      if (trimmed == "none" || trimmed == "NONE") {
        // Explicit same-origin only
      } else if (trimmed == "*") {
        allowAnyOrigin = true;
      } else {
        allowedOrigins.push_back(trimmed);
      }
    }
    if (comma == std::string::npos) {
      break;
    }
    pos = comma + 1;
  }
}

std::string WebController::resolveCorsOrigin(struct mg_connection *conn) const {
  const char *origin = mg_get_header(conn, "Origin");
  if (!origin || !origin[0]) {
    return "";
  }
  if (allowAnyOrigin) {
    return "*";
  }
  for (size_t i = 0; i < allowedOrigins.size(); i++) {
    if (allowedOrigins[i] == origin) {
      return origin;
    }
  }
  // Always allow same-origin requests matching the Host header.
  const char *host = mg_get_header(conn, "Host");
  if (host && host[0]) {
    std::string httpOrigin = std::string("http://") + host;
    std::string httpsOrigin = std::string("https://") + host;
    if (httpOrigin == origin || httpsOrigin == origin) {
      return origin;
    }
  }
  return "";
}

void WebController::sendCorsHeaders(struct mg_connection *conn) const {
  std::string allowed = resolveCorsOrigin(conn);
  if (!allowed.empty()) {
    mg_send_header(conn, "Access-Control-Allow-Origin", allowed.c_str());
    if (allowed != "*") {
      mg_send_header(conn, "Vary", "Origin");
    }
  }
}

std::string WebController::buildCorsHeaderString(struct mg_connection *conn) const {
  std::string allowed = resolveCorsOrigin(conn);
  if (allowed.empty()) {
    return "";
  }
  std::string hdrs = "Access-Control-Allow-Origin: " + allowed + "\r\n";
  if (allowed != "*") {
    hdrs += "Vary: Origin\r\n";
  }
  return hdrs;
}

void WebController::emitCapabilities(char *buf, size_t buf_len) const {
  snprintf(buf, buf_len,
      "{\"apiVersion\":2,\"offline\":%s,\"maxAxes\":8,\"jogHeartbeatMs\":%d,"
      "\"features\":{\"capabilities\":true,\"deadmanJog\":true,\"mdi\":true,\"fixtures\":true,\"semanticResources\":true}}",
      offline ? "true" : "false",
      GetJogTimeoutMs());
}

int WebController::Setup(){
  log_info("Initialize");
  char fileName[256];
  if (!absolutePath("settings/machine.json", fileName)) return -1;
  MappedFile mmFile;
  if(mmapNamedFile(mmFile, fileName)){
    log_info("Failed to read machine settings: %s", fileName);
    return -1;
  }

  json_token *setup = parse_json2(mmFile.addr, mmFile.filesize);
  if (!setup) {
    log_info("Invalid machine settings JSON: %s", fileName);
    unmapFile(mmFile);
    return -1;
  }
  settings_file->SetFile(fileName);
  if (absolutePath("data/Default.tbl", fileName))
    wcscpy_s(Interpreter->ToolFile, MAX_PATH, kmx::strtowstr(fileName));
  // Start with no selected program. Selecting a machine must not select/run G-code.
  free(setup);
  unmapFile(mmFile);
  return 0;
}


void WebController::PrintInfo(){
  mq->PrintInfo();


  struct mg_connection *c = NULL;
  int websockets = 0;
  int connections = 0;
  // Iterate over all connections, and push current time message to websocket ones.
  for (c = mg_next(server, c); c != NULL; c = mg_next(server, c)) {
    if (c->is_websocket) {
      websockets++;
    } else {
      connections++;
    }
  }

  fprintf(stdout, "Websockets   :%d\n", websockets);
  fprintf(stdout, "Connections  :%d\n", connections);
  fprintf(stdout, "State        :%s\n", this->interpreting ? "Interpreting" : "Stopped");
  fprintf(stdout, "Config       :%s (%d)\n", this->settings_file->path, this->settings_file->timestamp);
  fprintf(stdout, "File         :%s (%d)\n", this->current_gcode_file->path, this->current_gcode_file->timestamp);
  fprintf(stdout, "Line         :%d\n", this->currentLine);
  fprintf(stdout, "FeedHold     :%d\n", this->main_status.StopImmediateState);
  fprintf(stdout, "Simulating   :%d\n", this->simulate);
}



#define MEMCPY(to, from, size) memcpy(to, from, size); to += size;
void WebController::UpdateClient() {

  CCoordMotion *CM = Interpreter->CoordMotion;
  int current_file_len = strlen(current_gcode_file->path);
  int current_machine_len = strlen(settings_file->path);
  //copy struct and avoid padding wich may differ on platforms
  size_t size = 456 + 6*8 + 4*4 + current_file_len+4 +current_machine_len+4 + 8;//sizeof(main_status);
  char * msg = (char*)calloc(1, size);
  char * msgPtr = msg;
  //client does not expect sizeof(int) but exaclyt 4 bytes for an int
  MEMCPY(msgPtr, &main_status.VersionAndSize, 4);
  MEMCPY(msgPtr, &main_status.ADC, 96);
  MEMCPY(msgPtr, &main_status.DAC, 32);
  MEMCPY(msgPtr, &main_status.PWM, 64);
  //struct padding 4 avoided here
  MEMCPY(msgPtr, &main_status.Position, 64);
  MEMCPY(msgPtr, &main_status.Dest, 64);
  MEMCPY(msgPtr, &main_status.OutputChan0, 8);
  MEMCPY(msgPtr, &main_status.InputModes, 4);
  MEMCPY(msgPtr, &main_status.InputModes2, 4);
  MEMCPY(msgPtr, &main_status.OutputModes, 4);
  MEMCPY(msgPtr, &main_status.OutputModes2, 4);
  MEMCPY(msgPtr, &main_status.Enables, 4);
  MEMCPY(msgPtr, &main_status.AxisDone, 4);
  MEMCPY(msgPtr, &main_status.BitsDirection, 8);
  MEMCPY(msgPtr, &main_status.BitsState, 8);
  MEMCPY(msgPtr, &main_status.SnapBitsDirection0, 4);
  MEMCPY(msgPtr, &main_status.SnapBitsDirection1, 4);
  MEMCPY(msgPtr, &main_status.SnapBitsState0, 4);
  MEMCPY(msgPtr, &main_status.SnapBitsState1, 4);
  MEMCPY(msgPtr, &main_status.KanalogBitsStateInputs, 4);
  MEMCPY(msgPtr, &main_status.KanalogBitsStateOutputs, 4);
  MEMCPY(msgPtr, &main_status.RunOnStartUp, 4);
  MEMCPY(msgPtr, &main_status.ThreadActive, 4);
  MEMCPY(msgPtr, &main_status.StopImmediateState, 4);
  //struct padding 4 avoided here
  if(connected && !simulate){
    MEMCPY(msgPtr, &main_status.TimeStamp, 8);
  } else {
    //Timestamp is not acually used other than to see if backend is connected. Send seconds since midnight
    time_t service_console_time = time(NULL);
    double timeStamp = service_console_time % 86400;
    MEMCPY(msgPtr, &timeStamp, 8);
  }
  MEMCPY(msgPtr, &main_status.PC_comm, 32);
  MEMCPY(msgPtr, &main_status.VirtualBits, 4);
  MEMCPY(msgPtr, &main_status.VirtualBitsEx0, 4);
  //total size 456 instead of 464 with padding

  double x,y,z,a,b,c;
  if(connected && !simulate){

    double ActsDest[MAX_ACTUATORS];

    for (int i=0; i<MAX_ACTUATORS; i++) ActsDest[i]=0.0;

    if (CM->x_axis >=0) ActsDest[CM->x_axis] = main_status.Dest[CM->x_axis];
    if (CM->y_axis >=0) ActsDest[CM->y_axis] = main_status.Dest[CM->y_axis];
    if (CM->z_axis >=0) ActsDest[CM->z_axis] = main_status.Dest[CM->z_axis];
    if (CM->a_axis >=0) ActsDest[CM->a_axis] = main_status.Dest[CM->a_axis];
    if (CM->b_axis >=0) ActsDest[CM->b_axis] = main_status.Dest[CM->b_axis];
    if (CM->c_axis >=0) ActsDest[CM->c_axis] = main_status.Dest[CM->c_axis];

    CM->Kinematics->TransformActuatorstoCAD(ActsDest,&x,&y,&z,&a,&b,&c);

    bool MachineCoords = true;
    if (MachineCoords){
      Interpreter->ConvertAbsoluteToMachine(x,y,z,a,b,c,&x,&y,&z,&a,&b,&c);
    } else {
      Interpreter->ConvertAbsoluteToInterpreterCoord(x,y,z,a,b,c,&x,&y,&z,&a,&b,&c);
    }

  } else {
    x = CM->current_x;
    y = CM->current_y;
    z = CM->current_z;
    a = CM->current_a;
    b = CM->current_b;
    c = CM->current_c;
    Interpreter->ConvertAbsoluteToMachine(x,y,z,a,b,c,&x,&y,&z,&a,&b,&c);
  }

  MEMCPY(msgPtr, &x, 8);
  MEMCPY(msgPtr, &y, 8);
  MEMCPY(msgPtr, &z, 8);
  MEMCPY(msgPtr, &a, 8);
  MEMCPY(msgPtr, &b, 8);
  MEMCPY(msgPtr, &c, 8);
  MEMCPY(msgPtr, &connected, 1);
  MEMCPY(msgPtr, &simulate, 1);
  MEMCPY(msgPtr, &interpreting, 1);
  MEMCPY(msgPtr, &currentLine, 4);

  MEMCPY(msgPtr, &current_file_len, 4);
  MEMCPY(msgPtr, current_gcode_file->path, current_file_len);
  MEMCPY(msgPtr, &current_gcode_file->timestamp, 4);

  MEMCPY(msgPtr, &current_machine_len, 4);
  MEMCPY(msgPtr, settings_file->path, current_machine_len);
  MEMCPY(msgPtr, &settings_file->timestamp, 4);

  // Append active interpreter units & distance mode in the trailing reserved bytes
  // (backwards-compatible with older clients that ignore trailing bytes):
  // length_units: 1 = inches (G20), 2 = mm (G21); distance_mode: 0 = G90, 1 = G91.
  unsigned char length_units =
      (Interpreter->p_setup && Interpreter->p_setup->length_units == CANON_UNITS_MM) ? 2 : 1;
  unsigned char distance_mode =
      (Interpreter->p_setup && Interpreter->p_setup->distance_mode == MODE_INCREMENTAL) ? 1 : 0;
  unsigned char block_delete =
      (Interpreter->p_setup && Interpreter->p_setup->block_delete) ? 1 : 0;
  MEMCPY(msgPtr, &length_units, 1);
  MEMCPY(msgPtr, &distance_mode, 1);
  MEMCPY(msgPtr, &block_delete, 1);

/*
  if (Interpreter->p_setup->distance_mode==MODE_ABSOLUTE)
    CheckRadioButton(IDC_Rel,IDC_Abs,IDC_Abs);
  else
    CheckRadioButton(IDC_Rel,IDC_Abs,IDC_Rel);

  if (Interpreter->p_setup->length_units==CANON_UNITS_INCHES)
    CheckRadioButton(IDC_mm,IDC_inch,IDC_inch);
  else if (Interpreter->p_setup->length_units==CANON_UNITS_MM)
    CheckRadioButton(IDC_mm,IDC_inch,IDC_mm);
*/
  //needs to be a call back or implemented in subclass
  PushClientData(WEBSOCKET_OPCODE_BINARY, msg, size);

  free(msg);
}

//
/**
 *It is not allowed to call any function that takes mg_server from other thread than poll thread
 *Hence this function must only be called from poll thread
 */
int WebController::DoCallback(const char *data){
  return PushClientData(WEBSOCKET_OPCODE_TEXT, data, strlen(data));
}

int WebController::OnEventRequest(struct mg_connection *conn) {
  if (!strcmp(conn->request_method, "OPTIONS")) {
    //Dont let mongoose handle preflight request
    const char *origin = mg_get_header(conn, "Origin");
    std::string allowed = resolveCorsOrigin(conn);
    if (origin && origin[0] && allowed.empty()) {
      mg_send_status(conn, 403);
      mg_printf_data(conn, "%s", "Origin not allowed");
      return MG_TRUE;
    }
    mg_send_status(conn, 204);
    if (!allowed.empty()) {
      mg_send_header(conn, "Access-Control-Allow-Origin", allowed.c_str());
      if (allowed != "*") {
        mg_send_header(conn, "Vary", "Origin");
      }
    }
    mg_send_header(conn, "Access-Control-Allow-Methods", "POST, GET, PUT, DELETE, OPTIONS");
    mg_send_header(conn, "Access-Control-Allow-Headers", "Content-Type, Authorization");
    const char *pna = mg_get_header(conn, "Access-Control-Request-Private-Network");
    if (pna && !strcmp(pna, "true") && !allowed.empty()) {
      mg_send_header(conn, "Access-Control-Allow-Private-Network", "true");
    }
    mg_send_header(conn, "Access-Control-Max-Age", "3600");
    return MG_TRUE;
  }

  if (conn->is_websocket) {
    char * content = strndup(conn->content, conn->content_len);
    //debug("MG_REQUEST websocket. content:\"%s\"",content);
    this->OnReceiveClientData(content);
    free(content);
    return MG_TRUE;
  } else if (isUploadRequest(conn)) {
    HandleUploadRequest(conn);
    return MG_TRUE; // Tell Mongoose we're done with this request
  } else if (isApiRequest(conn)) {
    //Starts with /api but can be anything
    return HandleApiRequest(conn);
  } else if(isMachineDataRequest(conn)){
      //This is just to send headers for cors
      //mongoose sends file if we remove this
      //but the acces controll headers will be missing
      //results in cors errors
      //It is possible to define MONGOOSE_USE_EXTRA_HTTP_HEADERS
      //to force extra headers but that wont be dynamic if needed
      char file[MAX_PATH];
       if (!absolutePath(conn->uri + 1, file)) {
         mg_send_status(conn, 403);
         mg_printf_data(conn, "%s", "Machine resource path denied");
         return MG_TRUE;
       }
      std::string headers = buildCorsHeaderString(conn);
      mg_send_file(conn, file, headers.c_str());
      return MG_MORE;
  } else if(isRegisteredRoute(conn)){
    //This might be removed. Will be handled in nginx
    // Might also come in hande when developing
    //const char * file = "index.html";
    std::string file = std::string(mg_get_option(server, "document_root")) + "/index.html";
    const char * headers ="";
    mg_send_file(conn, file.c_str(), headers);
    return MG_MORE;
  }
  return MG_FALSE;
}

// Mongoose sends MG_RECV for every received POST chunk.
// When last POST chunk is received, Mongoose sends MG_REQUEST, then MG_CLOSE.
int WebController::OnEventRecv(struct mg_connection *conn) {
  if (conn->is_websocket) {
    return 0; //MG_FALSE Do not discard anything from receive buffer;
  } else {

    if (isUploadRequest(conn)) {
      //returns written bytes to discard from receive buffer
      return HandleUploadReceiveEvent(conn);
    }
    return 0; //MG_FALSE Do not discard anything from receive buffer;
  }
}

int WebController::OnEventClose(struct mg_connection *conn) {
  if (conn->is_websocket) {
    this->StopAllJogs();
  }
  // Make sure we free all allocated resources
  if (conn->connection_param != NULL) {
    fclose((FILE *) conn->connection_param);
    conn->connection_param = NULL;
    debug("handle close upload");
  }
  return MG_TRUE;
}

int WebController::OnEventPoll(struct mg_connection *conn) {
  this->Poll();
  return MG_FALSE; //Return value is said to be ignored on MG_POLL but does'nt seem to be
}
int WebController::OnEventWsConnect(struct mg_connection *conn) {
  //if websocket /ws is param here
  //printf("event %d param: %s\n", ev, conn->uri);

  //We need to send something to the websocket
  DoCallback("KMotionX");
  return MG_FALSE;
}

int WebController::PushClientData(int opCode, const char *data, size_t data_len){
  struct mg_connection *c = NULL;
  int nrOfClients = 0;
  char * dst = NULL;
  const char * buf;
  if(opCode == WEBSOCKET_OPCODE_TEXT){
    //We need to ensure that client can decode as UTF-8
    data_len = expand_non_ascii(&dst,data,data_len);
    buf = dst;
  } else {
    buf = data;
  }

  // Iterate over all connections, and push current time message to websocket ones.
  for (c = mg_next(server, c); c != NULL; c = mg_next(server, c)) {
    if (c->is_websocket) {
      mg_websocket_write(c, opCode, buf, data_len);
      nrOfClients++;
    }
  }
  free(dst);
  return nrOfClients;
}

bool WebController::isUploadRequest(struct mg_connection *conn){
  //strcmp(conn->uri, "/upload") == conn->uri;
  return strstr(conn->uri, "/upload") == conn->uri;
}
bool WebController::isMachineDataRequest(struct mg_connection *conn){
  return strncmp(conn->uri, "/settings/fonts/", 16) == 0 ||
      strncmp(conn->uri, "/settings/textures/", 19) == 0;
}
bool WebController::isApiRequest(struct mg_connection *conn){
  return strstr(conn->uri, "/api") == conn->uri;
}
bool WebController::isRegisteredRoute(struct mg_connection *conn){
   if(!strcmp(conn->uri, "/") || !strcmp(conn->uri, "/gcode") ||
       !strcmp(conn->uri, "/debug") || !strcmp(conn->uri, "/ccode") ||
       !strcmp(conn->uri, "/laser") || !strcmp(conn->uri, "/import") ||
       !strcmp(conn->uri, "/settings") ||
       strstr(conn->uri, "/kmx/gcode") == conn->uri ||
      strstr(conn->uri, "/kmx/debug") == conn->uri || 
      strstr(conn->uri, "/kmx/ccode") == conn->uri ||
      strstr(conn->uri, "/kmx/laser") == conn->uri ||
      strstr(conn->uri, "/kmx/import") == conn->uri ||
      strstr(conn->uri, "/kmx/settings") == conn->uri){
      //printf("%s\n", conn->uri);
      return true;
  }
  return false;
}

int WebController::HandleUploadReceiveEvent(struct mg_connection *conn){
  FILE *fp = (FILE *) conn->connection_param;

  // Open temporary file where we going to write data
  if (fp == NULL && ((conn->connection_param = fp = tmpfile())) == NULL) {
    return -1;  // Close connection on error
  }
  // Return number of bytes written to a temporary file: that is how many
  // bytes we want to discard from the receive buffer
  return fwrite(conn->content, 1, conn->content_len, fp);
}
void WebController::HandleUploadRequest(struct mg_connection *conn){

  char msg[256];
  FILE *fp = (FILE *) conn->connection_param;
  if (fp != NULL) {

    // Temp file will be destroyed after fclose(), do something with the
    // data here -- for example, parse it and extract uploaded files.
    // As an example, we just echo the whole POST buffer back to the client.
    rewind(fp);
    MappedFile mmFile;
    if(mmapFile(mmFile, fp)){
      debug("Failed to read setup file");
      return;
    }
    size_t filesize=0;

    const char *data;
    int data_len, ofs = 0, mapOffset = 0;
    char var_name[100], file_name[256];
    char absoluteFile[256] = {0};
    FILE * pFile; 
    while ((ofs = mg_parse_multipart(mmFile.addr + mapOffset, mmFile.filesize - mapOffset,
                                     var_name, sizeof(var_name),
                                     file_name, sizeof(file_name),
                                     &data, &data_len)) > 0) {
      mapOffset += ofs;
     
      if (!absolutePath(file_name, absoluteFile)) {
        unmapFile(mmFile);
        mg_send_status(conn, 403);
        sendCorsHeaders(conn);
        mg_printf_data(conn, "%s", "Machine file path denied");
        OnEventClose(conn);
        return;
      }
      
      //TODO open file only when file_name changes 
      pFile = fopen (absoluteFile, "w+");

      if(pFile){
        size_t written = fwrite (data , sizeof(char), data_len, pFile);
        if(written != data_len){
          this->DoErrorMessage("Error writing to file");
          //ErrMsgHandler(strerror(errno));
        } else{
          filesize += written;
        }
        if(fclose (pFile) == EOF){
          snprintf(msg,sizeof(msg)-1, "Failed to close file %s\n",absoluteFile);
          this->DoErrorMessage(msg);
          this->DoErrorMessage(strerror(errno));
        }
      } else {
        snprintf(msg,sizeof(msg)-1, "Failed to open file %s\n",absoluteFile);
        this->DoErrorMessage(msg);
        this->DoErrorMessage(strerror(errno));
        unmapFile(mmFile);
        mg_send_status(conn, 400);
        mg_printf_data(conn, "%s", "Unable to write machine file");
        OnEventClose(conn);
        return;
      }
    }
    unmapFile(mmFile);
    if(filesize == 0 /*filesize != tmpfilesize*/){
      snprintf(msg,sizeof(msg)-1, "Bytes written %ld of %ld\n",filesize, mmFile.filesize);
      this->DoErrorMessage(msg);
    }
    //TODO updating timestamp should be made in poll loop to detect outside changes to file.
    if(strcmp(absoluteFile, current_gcode_file->path) == 0){
      current_gcode_file->Update();
    }
    //need to send response back to client to avoid wating connection
    sendCorsHeaders(conn);
    mg_send_header(conn, "Content-Type", "text/plain");
    mg_printf_data(conn,
        "Written %ld bytes to file: %s\n\n",
        filesize,
        absoluteFile);
  } else {
    mg_printf_data(conn, "%s", "Had no data to write...\n\n");
  }
  //MG_CLOSE event is not raised by mongoose as expected. Need to close file
  OnEventClose(conn);
}

static bool decodeUrlSegment(const char *src, std::string &out) {
  out.clear();
  if (!src || !src[0]) return false;
  for (size_t i = 0; src[i] != '\0'; i++) {
    if (src[i] == '%' && isxdigit((unsigned char)src[i + 1]) && isxdigit((unsigned char)src[i + 2])) {
      char hex[3] = { src[i + 1], src[i + 2], '\0' };
      char ch = (char)strtol(hex, NULL, 16);
      if (ch == '\0') return false;
      out.push_back(ch);
      i += 2;
    } else if (src[i] == '+') {
      out.push_back(' ');
    } else {
      out.push_back(src[i]);
    }
  }
  // Reject path traversal or subdirectories in single-item resource names
  if (out.empty() || out == "." || out == ".." ||
      out.find('/') != std::string::npos || out.find('\\') != std::string::npos ||
      out.find("..") != std::string::npos) {
    return false;
  }
  return true;
}

static bool fileExistsRegular(const char *absPath) {
  struct stat st;
  return stat(absPath, &st) == 0 && S_ISREG(st.st_mode);
}

static void collectDirRegularFiles(const char *dirPath, std::set<std::string> &names) {
  DIR *dp = opendir(dirPath);
  if (!dp) return;
  struct dirent *ep;
  while ((ep = readdir(dp)) != NULL) {
    if (ep->d_name[0] == '.') continue;
    std::string full = std::string(dirPath) + "/" + ep->d_name;
    if (fileExistsRegular(full.c_str())) {
      names.insert(ep->d_name);
    }
  }
  closedir(dp);
}

int WebController::ServeResolvedFile(struct mg_connection *conn, const char *absPath, const char *contentType) {
  FILE *fp = fopen(absPath, "rb");
  if (!fp) {
    mg_send_status(conn, 404);
    sendCorsHeaders(conn);
    mg_printf_data(conn, "%s", "Resource not found");
    return MG_TRUE;
  }
  fseek(fp, 0, SEEK_END);
  long sz = ftell(fp);
  fseek(fp, 0, SEEK_SET);
  if (sz < 0) {
    fclose(fp);
    mg_send_status(conn, 500);
    sendCorsHeaders(conn);
    mg_printf_data(conn, "%s", "Failed to stat resource");
    return MG_TRUE;
  }
  std::string data;
  data.resize((size_t)sz);
  if (sz > 0) {
    size_t readBytes = fread(&data[0], 1, (size_t)sz, fp);
    data.resize(readBytes);
  }
  fclose(fp);
  sendCorsHeaders(conn);
  mg_send_header(conn, "Cache-Control", "no-store");
  mg_send_header(conn, "Content-Type", contentType);
  mg_send_data(conn, data.data(), (int)data.size());
  return MG_TRUE;
}

int WebController::ServeMachineFile(struct mg_connection *conn, const char *relPath, const char *contentType) {
  char resolved[MAX_PATH];
  if (!absolutePath(relPath, resolved)) {
    mg_send_status(conn, 403);
    sendCorsHeaders(conn);
    mg_printf_data(conn, "%s", "Machine resource path denied");
    return MG_TRUE;
  }
  return ServeResolvedFile(conn, resolved, contentType);
}

int WebController::WriteMachineFile(struct mg_connection *conn, const char *relPath, const char *data, size_t len) {
  char resolved[MAX_PATH];
  if (!absolutePath(relPath, resolved)) {
    mg_send_status(conn, 403);
    sendCorsHeaders(conn);
    mg_printf_data(conn, "%s", "Machine resource path denied");
    return MG_TRUE;
  }
  FILE *fp = fopen(resolved, "wb");
  if (!fp) {
    mg_send_status(conn, 400);
    sendCorsHeaders(conn);
    mg_printf_data(conn, "%s", "Unable to write machine resource");
    return MG_TRUE;
  }
  size_t written = len > 0 ? fwrite(data, 1, len, fp) : 0;
  fclose(fp);
  if (written != len) {
    mg_send_status(conn, 500);
    sendCorsHeaders(conn);
    mg_printf_data(conn, "%s", "Incomplete write");
    return MG_TRUE;
  }
  if (strcmp(resolved, current_gcode_file->path) == 0) {
    current_gcode_file->Update();
  }
  sendCorsHeaders(conn);
  mg_send_header(conn, "Content-Type", "application/json");
  mg_printf_data(conn, "{\"ok\":true,\"bytes\":%zu}", written);
  return MG_TRUE;
}

static bool compareFileNamesCaseInsensitive(const std::string &a, const std::string &b) {
  size_t len = std::min(a.size(), b.size());
  for (size_t i = 0; i < len; ++i) {
    unsigned char ca = static_cast<unsigned char>(tolower(static_cast<unsigned char>(a[i])));
    unsigned char cb = static_cast<unsigned char>(tolower(static_cast<unsigned char>(b[i])));
    if (ca != cb) return ca < cb;
  }
  if (a.size() != b.size()) return a.size() < b.size();
  return a < b;
}

int WebController::ListMachineDirJson(struct mg_connection *conn, const char *relDir) {
  char resolved[MAX_PATH];
  if (!absolutePath(relDir, resolved)) {
    mg_send_status(conn, 403);
    sendCorsHeaders(conn);
    mg_printf_data(conn, "%s", "Machine directory denied");
    return MG_TRUE;
  }
  DIR *dp = opendir(resolved);
  std::string out = "{\"files\":[";
  if (dp) {
    struct Entry {
      std::string name;
      int type;
    };
    std::vector<Entry> entries;
    struct dirent *ep;
    while ((ep = readdir(dp)) != NULL) {
      if (ep->d_name[0] == '.') continue;
      entries.push_back({ep->d_name, (int)ep->d_type});
    }
    closedir(dp);
    std::sort(entries.begin(), entries.end(), [](const Entry &a, const Entry &b) {
      bool aDir = (a.type == DT_DIR);
      bool bDir = (b.type == DT_DIR);
      if (aDir != bDir) return aDir;
      return compareFileNamesCaseInsensitive(a.name, b.name);
    });
    for (size_t i = 0; i < entries.size(); ++i) {
      if (i > 0) out += ",";
      char entryBuf[512];
      json_emit(entryBuf, sizeof(entryBuf), "{s:s,s:i}", "name", entries[i].name.c_str(), "type", entries[i].type);
      out += entryBuf;
    }
  }
  out += "]}";
  sendCorsHeaders(conn);
  mg_send_header(conn, "Cache-Control", "no-store");
  mg_send_header(conn, "Content-Type", "application/json");
  mg_send_data(conn, out.data(), (int)out.size());
  return MG_TRUE;
}

int WebController::HandleSemanticResourceRequest(struct mg_connection *conn) {
  const char *uri = conn->uri;
  const char *method = conn->request_method;
  bool isGet = strcmp(method, "GET") == 0;
  bool isPut = strcmp(method, "PUT") == 0;
  bool isDelete = strcmp(method, "DELETE") == 0;

  if (!isGet && !isPut && !isDelete) {
    return -1;
  }

  // 1. Machine settings: GET / PUT /api/kmx/machine
  if (strcmp(uri, "/api/kmx/machine") == 0) {
    if (isGet) {
      return ServeMachineFile(conn, "settings/machine.json", "application/json");
    }
    if (isPut) {
      int res = WriteMachineFile(conn, "settings/machine.json", conn->content ? conn->content : "", conn->content_len);
      UpdateMotionParams();
      return res;
    }
  }

  // 2. Tool table: GET / PUT /api/kmx/tools
  if (strcmp(uri, "/api/kmx/tools") == 0) {
    if (isGet) {
      return ServeMachineFile(conn, "data/Default.tbl", "text/plain; charset=utf-8");
    }
    if (isPut) {
      return WriteMachineFile(conn, "data/Default.tbl", conn->content ? conn->content : "", conn->content_len);
    }
  }

  // 3. Kinematics: GET / PUT / DELETE /api/kmx/kinematics
  if (strcmp(uri, "/api/kmx/kinematics") == 0) {
    if (isGet) {
      char resolved[MAX_PATH];
      if (!absolutePath("data/Kinematics.txt", resolved)) {
        mg_send_status(conn, 403);
        sendCorsHeaders(conn);
        mg_printf_data(conn, "%s", "Machine resource path denied");
        return MG_TRUE;
      }
      if (!fileExistsRegular(resolved)) {
        mg_send_status(conn, 204);
        sendCorsHeaders(conn);
        mg_send_header(conn, "Cache-Control", "no-store");
        mg_send_data(conn, "", 0);
        return MG_TRUE;
      }
      return ServeResolvedFile(conn, resolved, "text/plain; charset=utf-8");
    }
    if (isPut) {
      return WriteMachineFile(conn, "data/Kinematics.txt", conn->content ? conn->content : "", conn->content_len);
    }
    if (isDelete) {
      char resolved[MAX_PATH];
      if (!absolutePath("data/Kinematics.txt", resolved)) {
        mg_send_status(conn, 403);
        sendCorsHeaders(conn);
        mg_printf_data(conn, "%s", "Path denied");
        return MG_TRUE;
      }
      remove(resolved);
      sendCorsHeaders(conn);
      mg_send_header(conn, "Content-Type", "application/json");
      mg_printf_data(conn, "{\"ok\":true}");
      return MG_TRUE;
    }
  }

  // 4. Tool 3D images: GET /api/kmx/tool-images & GET/PUT /api/kmx/tool-images/:name
  //    Reads machine-local data/tool-images (plus legacy data/ToolImages) and falls back
  //    to shared installed <share/kmx>/tool-images. Uploads always write to data/tool-images.
  if (strcmp(uri, "/api/kmx/tool-images") == 0 && isGet) {
    std::set<std::string> names;
    char dirBuf[MAX_PATH];
    if (absolutePath("data/tool-images", dirBuf)) {
      collectDirRegularFiles(dirBuf, names);
    }
    if (absolutePath("data/ToolImages", dirBuf)) {
      collectDirRegularFiles(dirBuf, names);
    }
    const char *resRoot = kmx::getResourcePath();
    if (resRoot && resRoot[0]) {
      std::string sharedDir = std::string(resRoot) + "/tool-images";
      collectDirRegularFiles(sharedDir.c_str(), names);
    }
    std::string out = "{\"files\":[";
    bool first = true;
    for (std::set<std::string>::const_iterator it = names.begin(); it != names.end(); ++it) {
      if (!first) out += ",";
      first = false;
      char entryBuf[512];
      json_emit(entryBuf, sizeof(entryBuf), "{s:s,s:i}", "name", it->c_str(), "type", (int)DT_REG);
      out += entryBuf;
    }
    out += "]}";
    sendCorsHeaders(conn);
    mg_send_header(conn, "Content-Type", "application/json");
    mg_send_data(conn, out.data(), (int)out.size());
    return MG_TRUE;
  }
  if (strncmp(uri, "/api/kmx/tool-images/", 21) == 0) {
    std::string name;
    if (!decodeUrlSegment(uri + 21, name)) {
      mg_send_status(conn, 400);
      sendCorsHeaders(conn);
      mg_printf_data(conn, "%s", "Invalid tool image name");
      return MG_TRUE;
    }
    if (isGet) {
      char resolved[MAX_PATH];
      std::string localLower = "data/tool-images/" + name;
      if (absolutePath(localLower.c_str(), resolved) && fileExistsRegular(resolved)) {
        return ServeResolvedFile(conn, resolved, "application/octet-stream");
      }
      std::string localLegacy = "data/ToolImages/" + name;
      if (absolutePath(localLegacy.c_str(), resolved) && fileExistsRegular(resolved)) {
        return ServeResolvedFile(conn, resolved, "application/octet-stream");
      }
      const char *resRoot = kmx::getResourcePath();
      if (resRoot && resRoot[0]) {
        std::string sharedFile = std::string(resRoot) + "/tool-images/" + name;
        if (fileExistsRegular(sharedFile.c_str())) {
          return ServeResolvedFile(conn, sharedFile.c_str(), "application/octet-stream");
        }
      }
      mg_send_status(conn, 404);
      sendCorsHeaders(conn);
      mg_printf_data(conn, "%s", "Resource not found");
      return MG_TRUE;
    }
    if (isPut) {
      char dirBuf[MAX_PATH];
      if (absolutePath("data/tool-images", dirBuf)) {
        mkdir(dirBuf, 0755);
      }
      std::string relPath = "data/tool-images/" + name;
      return WriteMachineFile(conn, relPath.c_str(), conn->content ? conn->content : "", conn->content_len);
    }
  }

  // 5. CNC programs: GET /api/kmx/programs & GET/PUT /api/kmx/programs/:name
  if (strcmp(uri, "/api/kmx/programs") == 0 && isGet) {
    return ListMachineDirJson(conn, "gcode");
  }
  if (strncmp(uri, "/api/kmx/programs/", 18) == 0) {
    std::string name;
    if (!decodeUrlSegment(uri + 18, name)) {
      mg_send_status(conn, 400);
      sendCorsHeaders(conn);
      mg_printf_data(conn, "%s", "Invalid program name");
      return MG_TRUE;
    }
    std::string relPath = "gcode/" + name;
    if (isGet) {
      return ServeMachineFile(conn, relPath.c_str(), "text/plain; charset=utf-8");
    }
    if (isPut) {
      return WriteMachineFile(conn, relPath.c_str(), conn->content ? conn->content : "", conn->content_len);
    }
  }

  // 6. C-Programs: GET /api/kmx/c-programs & GET/PUT /api/kmx/c-programs/:name
  if (strcmp(uri, "/api/kmx/c-programs") == 0 && isGet) {
    return ListMachineDirJson(conn, "c-programs");
  }
  if (strncmp(uri, "/api/kmx/c-programs/", 20) == 0) {
    std::string name;
    if (!decodeUrlSegment(uri + 20, name)) {
      mg_send_status(conn, 400);
      sendCorsHeaders(conn);
      mg_printf_data(conn, "%s", "Invalid c-program name");
      return MG_TRUE;
    }
    std::string relPath = "c-programs/" + name;
    if (isGet) {
      return ServeMachineFile(conn, relPath.c_str(), "text/plain; charset=utf-8");
    }
    if (isPut) {
      return WriteMachineFile(conn, relPath.c_str(), conn->content ? conn->content : "", conn->content_len);
    }
  }

  return -1;
}

int WebController::HandleApiRequest(struct mg_connection *conn) {

  if (!strcmp(conn->request_method, "GET") && !strcmp(conn->uri, "/api/kmx/capabilities")) {
    emitCapabilities(gp_response, MAX_RESPONSE);
    sendCorsHeaders(conn);
    mg_send_header(conn, "Cache-Control", "no-store");
    mg_send_header(conn, "Content-Type", "application/json");
    mg_printf_data(conn, "%s", gp_response);
    return MG_TRUE;
  }

  int semanticResult = HandleSemanticResourceRequest(conn);
  if (semanticResult >= 0) {
    return semanticResult;
  }

  if (conn->content == NULL) {
    //Content is NULL if request method is GET
    debug("GET is not supported.");
    return MG_FALSE;
  }
  int result;

  char **ap, *argv[3], *input, *tofree;
  tofree = input = strdup(conn->uri); // should check for NULL

  for (ap = argv; (*ap = strsep(&input, "/")) != NULL;)
          if (**ap != '\0')
                  if (++ap >= &argv[3])
                          break;
  if (!strcmp("api", argv[0])) {
    debug("%s/%s/%s\n", argv[0],argv[1],argv[2]);
    result = HandleJsonRequest(conn,argv[1],argv[2]);
  } else {
    sendCorsHeaders(conn);
    mg_send_header(conn, "Content-Type", "text/plain");
    mg_printf_data(conn, "KMotionCNC API # query_string %s\n", (char *) conn->query_string);
    mg_printf_data(conn, "KMotionCNC API # uri %s\n", (char *) tofree);
    result = MG_TRUE;
  }
  free(tofree);
  return result;
}


//TODO To ensure no blocking callbacks are made from poll thread this
//function should be called from another thread.

int WebController::HandleJsonRequest(struct mg_connection *conn, const char *object, const char *func) {
  if (offline && strcmp(func, "openFile") && strcmp(func, "listDir") &&
      strcmp(func, "setGcodeFile") && strcmp(func, "onUpdateMotionParams") &&
      strcmp(func, "setMachineFile") && strcmp(func, "onGetCapabilities")) {
    mg_send_status(conn, 403);
    sendCorsHeaders(conn);
    mg_printf_data(conn, "%s", "Motion API disabled in offline preview");
    return MG_TRUE;
  }

  json_token *data = NULL;
  json_token *paramtoken;
  char *content;
  int params;
  int ret;

  content = strndup(conn->content, conn->content_len);
  debug("%s",content);

  free(content);

  data = parse_json2(conn->content, conn->content_len);
  if (data == NULL) {
    debug("parsing api request failed");
    return MG_FALSE;
  }

  params = 0;

  paramtoken = find_json_token(data, "params");
  if (paramtoken != NULL && paramtoken->type != JSON_TYPE_NULL) {
    if (paramtoken->type == JSON_TYPE_OBJECT) {
      params = 1;

    } else if (paramtoken->type == JSON_TYPE_ARRAY) {
      params = paramtoken->num_desc;
    } else {
      params = 1;
    }
  }

  //Reset global response string
  gp_response[0] = '\0';
  //gp_response = (char*) malloc(sizeof(char) * ( MAX_RESPONSE));
  ret = 0;
  if (!strcmp("kmx", object)) {
    if(FUNC_SIGP("setGcodeFile", 1)){
      char * file = NULL;
      toks(paramtoken, &file, 0);
      char resolved[256];
      if (!absolutePath(file, resolved)) {
        free(file);
        free(data);
        mg_send_status(conn, 403);
        mg_printf_data(conn, "%s", "Machine file path denied");
        return MG_TRUE;
      }
      this->LoadGcode(resolved);
      free(file);
    } else if(FUNC_SIGP("setMachineFile", 1)){
      // Machine selection is exclusively through ~/.kmxrc, not browser input.
      free(data);
      mg_send_status(conn, 409);
      mg_printf_data(conn, "%s", "Machine selection is configured through ~/.kmxrc");
      return MG_TRUE;
    } else if(FUNC_SIGP("listDir", 1)){
      ListDir(paramtoken);
    } else if(FUNC_SIGP("openFile", 1)){
      int result = OpenFile(conn, paramtoken);
      free(data);
      return result;
    } else if (FUNC_SIGP("jog", 2)) {
      int axis;
      int speed;
      toki(paramtoken + 1, &axis);
      toki(paramtoken + 2, &speed);
      this->Jog(axis, speed);
    } else if (FUNC_SIGP("onFeedhold", 0)) {
      this->Feedhold();
    } else if (FUNC_SIGP("onSimulate", 0)) {
      this->Simulate();
    } else if (FUNC_SIGP("onEmergencyStop", 0)) {
      this->EmergencyStop();
    } else if (FUNC_SIGP("onHalt", 0)) {
      this->Halt();
    } else if (FUNC_SIGP("onStep", 0)) {
      this->Step();
    } else if (FUNC_SIGP("onReset", 0)) {
      this->Reset();
    } else if (FUNC_SIGP("onCycleStart", 0)) {
      this->CycleStart();
    } else if(FUNC_SIGP("onUpdateMotionParams", 0)) {
      this->UpdateMotionParams();
    } else if (FUNC_SIGP("onInvokeAction", 1)) {
      BOOL FlushBeforeUnbufferedOperation = FALSE;
      int action;
      toki(paramtoken, &action);
      ret = this->InvokeAction(action,FlushBeforeUnbufferedOperation);
    } else if (FUNC_SIGP("onGetCapabilities", 0)) {
      emitCapabilities(gp_response, MAX_RESPONSE);
    } else if (FUNC_SIGP("onMdi", 1)) {
      char *gcode = NULL;
      toks(paramtoken, &gcode, 0);
      ret = this->Mdi(gcode);
      free(gcode);
    } else if (FUNC_SIGP("onSetFixture", 1)) {
      int fixture = 0;
      toki(paramtoken, &fixture);
      ret = this->SetFixture(fixture);
    } else if (FUNC_SIGP("onBlockDelete", 1)) {
      bool enabled = false;
      if (paramtoken->type == JSON_TYPE_TRUE || paramtoken->type == JSON_TYPE_FALSE) {
        tokb(paramtoken, &enabled);
      } else {
        int val = 0;
        toki(paramtoken, &val);
        enabled = val != 0;
      }
      ret = this->SetBlockDelete(enabled);
    } else if (FUNC_SIGP("onSetFro", 1)) {
      double factor = 1.0;
      tokd(paramtoken, &factor);
      ret = this->SetFeedRateOverride(factor);
    } else if (FUNC_SIGP("onSetSso", 1)) {
      double factor = 1.0;
      tokd(paramtoken, &factor);
      ret = this->SetSpindleRateOverride(factor);
    } else if (((FUNC_SIGP("onSetOrigin", 7)) || (FUNC_SIGP("onSetOrigin", 9))) &&
               paramtoken && paramtoken->type == JSON_TYPE_ARRAY) {
      int index = 0;
      double x = 0.0, y = 0.0, z = 0.0, a = 0.0, b = 0.0, c = 0.0, u = 0.0, v = 0.0;
      toki(paramtoken + 1, &index);
      tokd(paramtoken + 2, &x);
      tokd(paramtoken + 3, &y);
      tokd(paramtoken + 4, &z);
      tokd(paramtoken + 5, &a);
      tokd(paramtoken + 6, &b);
      tokd(paramtoken + 7, &c);
      if (params == 9) {
        tokd(paramtoken + 8, &u);
        tokd(paramtoken + 9, &v);
      }
      ret = this->SetOrigin(index, x, y, z, a, b, c, u, v);
    } else if (FUNC_SIGP("onDoErrorMessage", 1)) {
      char *p1 = NULL;
      toks(paramtoken, &p1, 0);
      this->DoErrorMessage(p1);
      EMIT_RESPONSE("[S]", p1);
      free(p1);
    } else {
      log_info("Function request is not part of API %s",func);
    }
  } else {
    log_info("API not implemented %s",object);
  }
  sendCorsHeaders(conn);
  mg_send_header(conn, "Content-Type", "application/json");

  //Need to send some data or connection will not be closed
  if (gp_response[0] == '\0') {
    EMIT_RESPONSE("N");
  }

  mg_printf_data(conn, "%s", gp_response);

  //free(gp_response);
  free(data);

  return MG_TRUE;
}

int WebController::OpenFile(struct mg_connection *conn, struct json_token *paramtoken){
  char * file = NULL;//"ng2/index.html";
  toks(paramtoken, &file, 0);
  if (file != NULL) {
    char resolved[256];
    if (!absolutePath(file, resolved)) {
      free(file);
      mg_send_status(conn, 403);
      sendCorsHeaders(conn);
      mg_printf_data(conn, "%s", "Machine file path denied");
      return MG_TRUE;
    }
    std::string headers = buildCorsHeaderString(conn);
    mg_send_file(conn, resolved, headers.c_str());
    free(file);
    return MG_MORE;
  }
  //Not needed here. Will result in 404 somehow
  //mg_send_header(conn, "Access-Control-Allow-Origin", ALLOWED_ORIGIN);
  return MG_TRUE;
}

void WebController::ListDir(struct json_token *paramtoken){
    char *dir = NULL;
    char absoluteDir[256];
    toks(paramtoken, &dir, 0);
    if (dir) {
      DIR *dp;
      struct dirent *ep;
      int w = 0,first=1;
      if (!absolutePath(dir, absoluteDir)) {
        free(dir);
        json_emit(gp_response, MAX_RESPONSE, "{s:s,s:[]}", "error",
                  "Machine directory path denied", "files");
        return;
      }
      dp = opendir (absoluteDir);
      if (dp != NULL){
          struct Entry {
            std::string name;
            int type;
          };
          std::vector<Entry> entries;
          while ((ep = readdir(dp))){
            if (!strcmp(ep->d_name, ".") || !strcmp(ep->d_name, "..")) continue;
            entries.push_back({ep->d_name, (int)ep->d_type});
          }
          (void) closedir (dp);
          std::sort(entries.begin(), entries.end(), [](const Entry &a, const Entry &b) {
            bool aDir = (a.type == DT_DIR);
            bool bDir = (b.type == DT_DIR);
            if (aDir != bDir) return aDir;
            return compareFileNamesCaseInsensitive(a.name, b.name);
          });
          w += json_emit(gp_response+w, MAX_RESPONSE-w, "{s: s, s: [", "dir", absoluteDir,"files");
          for (size_t i = 0; i < entries.size(); ++i) {
            if(first){
              first = 0;
              w += json_emit(gp_response+w, MAX_RESPONSE-w, "{s: s, s: i}", "name", entries[i].name.c_str(),"type",entries[i].type );
            } else {
              w += json_emit(gp_response+w, MAX_RESPONSE-w, ",{s: s, s: i}", "name", entries[i].name.c_str(),"type",entries[i].type );
            }
          }
          w += snprintf(gp_response+w, MAX_RESPONSE-w, "]}");
      } else {
        w += json_emit(gp_response+w, MAX_RESPONSE-w, "{s: s, s: []}", "dir", absoluteDir,"files");
        this->DoErrorMessage(strerror(errno));
      }
    }
    free(dir);
}

void WebController::OnReceiveClientData(const char * content) {
  int id = -1;
  int returnValue = -1;
  //we have a connection.
  //incoming answer from client
  if (strlen(content) > 39 && strstr(content, "CB_ACK") == content+9) {
    // answer looks like this {"type":"CB_ACK","id":<integer>,"returnValue":<integer>}
    if(sscanf(content, "{\"type\":\"CB_ACK\",\"id\":%d,\"returnValue\":%d}", &id, &returnValue) == 2){
      //only poll poll callbacks in here
      Acknowledge(id, returnValue);
    }
  }
}

void WebController::SetMotionParams(const char *buf, size_t len) {
  log_info("SetMotionParams");
  json_token *jsontoken = NULL;
  jsontoken = parse_json2(buf, len);
  if (!jsontoken) return;

  char * name = NULL;
  json_token *token;

  MOTION_PARAMS *p=Interpreter->GetMotionParams();
  double maxAccel,maxVel,maxJerk,countsPerUnit,radius;
  double breakAngle,collinearTol,cornerTol,facetAngle,tpLookahead,maxRapidFRO;

  breakAngle = collinearTol = cornerTol = facetAngle = tpLookahead = 0;
  maxRapidFRO = 1.0;
  json_double(jsontoken,"tplanner.breakangle",&breakAngle);
  json_double(jsontoken,"tplanner.cornertolerance",&cornerTol);
  json_double(jsontoken,"tplanner.lookahead",&tpLookahead);
  json_double(jsontoken,"tplanner.collineartolerance",&collinearTol);
  json_double(jsontoken,"tplanner.facetangle",&facetAngle);
  json_double(jsontoken,"tplanner.maxRapidFRO",&maxRapidFRO);

  p->BreakAngle = breakAngle;
  p->CollinearTol = collinearTol;
  p->CornerTol = cornerTol;
  p->FacetAngle = facetAngle;
  p->TPLookahead = tpLookahead;
  p->MaxRapidFRO = maxRapidFRO > 0.0 ? maxRapidFRO : 1.0;

  bool arcsToSegs = true;
  bool doRapidsAsFeeds = false;
  bool thirdOrderTP = false;
  bool cubicKnots = false;
  bool logSegments = false;
  bool actuatorLimits = false;
  json_bool(jsontoken, "tplanner.arcsToSegs", &arcsToSegs);
  json_bool(jsontoken, "tplanner.doRapidsAsFeeds", &doRapidsAsFeeds);
  json_bool(jsontoken, "tplanner.thirdOrderTP", &thirdOrderTP);
  json_bool(jsontoken, "tplanner.cubicKnots", &cubicKnots);
  json_bool(jsontoken, "tplanner.logSegments", &logSegments);
  json_bool(jsontoken, "tplanner.actuatorLimits", &actuatorLimits);

  char path[64];
  for(int i= 0;i<8;i++){

    snprintf(path, 64, "axes[%i]",i);
    token = find_json_token(jsontoken, path);
    if(token){
      maxAccel = maxVel = maxJerk = countsPerUnit = radius = 0.0;
      bool degrees = false;
      bool hasDegrees = json_bool(token, "degrees", &degrees);
      json_str(token,"name",&name,1);
      json_double(token,"countsPerUnit",&countsPerUnit);
      json_double(token,"maxAccel",&maxAccel);
      json_double(token,"maxVel",&maxVel);
      json_double(token,"maxJerk",&maxJerk);
      json_double(token,"radius",&radius);

      // default values from KMotionCNCDlg.cpp
      maxAccel = maxAccel == 0.0?0.01:maxAccel;
      maxVel = maxVel == 0.0?0.1:maxVel;
      //Zero on countPerUnit will abort GCode
      countsPerUnit = countsPerUnit == 0.0?100.0:countsPerUnit;
      switch (name ? name[0] : '\0') {
        case 'X':
          p->CountsPerInchX = countsPerUnit;
          p->MaxAccelX = maxAccel;
          p->MaxVelX = maxVel;
          p->MaxJerkX = maxJerk;
          break;
        case 'Y':
          p->CountsPerInchY = countsPerUnit;
          p->MaxAccelY = maxAccel;
          p->MaxVelY = maxVel;
          p->MaxJerkY = maxJerk;
          break;
        case 'Z':
          p->CountsPerInchZ = countsPerUnit;
          p->MaxAccelZ = maxAccel;
          p->MaxVelZ = maxVel;
          p->MaxJerkZ = maxJerk;
          break;
        case 'A':
          p->CountsPerInchA = countsPerUnit;
          p->MaxAccelA = maxAccel;
          p->MaxVelA = maxVel;
          p->MaxJerkA = maxJerk;
          p->RadiusA = radius;
          if (hasDegrees) p->DegreesA = degrees;
          break;
        case 'B':
          p->CountsPerInchB = countsPerUnit;
          p->MaxAccelB = maxAccel;
          p->MaxVelB = maxVel;
          p->MaxJerkB = maxJerk;
          p->RadiusB = radius;
          if (hasDegrees) p->DegreesB = degrees;
          break;
        case 'C':
          p->CountsPerInchC = countsPerUnit;
          p->MaxAccelC = maxAccel;
          p->MaxVelC = maxVel;
          p->MaxJerkC = maxJerk;
          p->RadiusC = radius;
          if (hasDegrees) p->DegreesC = degrees;
          break;
        case 'U':
          p->CountsPerInchU = countsPerUnit;
          p->MaxAccelU = maxAccel;
          p->MaxVelU = maxVel;
          p->MaxJerkU = maxJerk;
          break;
        case 'V':
          p->CountsPerInchV = countsPerUnit;
          p->MaxAccelV = maxAccel;
          p->MaxVelV = maxVel;
          p->MaxJerkV = maxJerk;
          break;
      }

    } else if (i < 6) {
      printf("Failed %s\n",path);
    }

  }
  free(name);

  // Actuator-Space Constraints (slots 0..7, mirrors KMotionCNCDlg::SetMotionParams)
  p->ActuatorLimits = actuatorLimits;
  for (int i = 0; i < MAX_TP_ACTUATORS; i++) {
    snprintf(path, 64, "tplanner.actuators[%i]", i);
    token = find_json_token(jsontoken, path);
    if (token) {
      double actScale = 0.0, actVel = 0.0, actAccel = 0.0, actJerk = 0.0;
      bool actDeg = false;
      json_double(token, "scale", &actScale);
      json_double(token, "maxVel", &actVel);
      json_double(token, "maxAccel", &actAccel);
      json_double(token, "maxJerk", &actJerk);
      json_bool(token, "degrees", &actDeg);
      p->ActScale[i] = actScale > 0.0 ? actScale : 100.0;
      p->MaxActVel[i] = actVel > 0.0 ? actVel : 0.1;
      p->MaxActAccel[i] = actAccel > 0.0 ? actAccel : 0.01;
      p->MaxActJerk[i] = actJerk >= 0.0 ? actJerk : 0.0;
      p->ActDegrees[i] = actDeg;
    }
  }
  if (p->ActuatorLimits) {
    p->CountsPerInchX = p->ActScale[0];
    p->CountsPerInchY = p->ActScale[1];
    p->CountsPerInchZ = p->ActScale[2];
    p->CountsPerInchA = p->ActScale[3];
    p->CountsPerInchB = p->ActScale[4];
    p->CountsPerInchC = p->ActScale[5];
    p->CountsPerInchU = p->ActScale[6];
    p->CountsPerInchV = p->ActScale[7];
  }

  p->ThirdOrderTP = thirdOrderTP;
  p->CubicKnots = cubicKnots;
  p->LogSegments = logSegments;
  p->ArcsToSegs = thirdOrderTP ? true : arcsToSegs;
  p->DoRapidsAsFeeds = thirdOrderTP ? true : doRapidsAsFeeds;

  //M2-M9,S index 2-9
  //userButtons index 11-20
  //M100-M119 index 21 -39
  //Special actions index 41 -48
  setInterpreterActionParams(jsontoken, 0,MAX_MCODE_ACTIONS_M1,"actions[%i]");
  setInterpreterActionParams(jsontoken, MCODE_ACTIONS_SPECIAL_OFFSET,MAX_MCODE_ACTIONS_SPECIAL,"specialActions[%i]");
  setInterpreterActionParams(jsontoken, MAX_MCODE_ACTIONS_M1,MAX_MCODE_ACTIONS_BUTTONS,"userActions[%i]");
  setInterpreterActionParams(jsontoken, MCODE_ACTIONS_M100_OFFSET,MAX_MCODE_ACTIONS_M100,"extendedActions[%i]");

  Interpreter->CoordMotion->SetTPParams();

  free(jsontoken);
}
void WebController::setInterpreterActionParams(struct json_token *jsontoken, int indexOffset, int count, const char* pathTemplate) {
  double dParam0, dParam1, dParam2, dParam3, dParam4;
  int action;
  char path[64];
  char *file = NULL;
  char *name = NULL;
  json_token *token;

  for(int i= 0;i<count;i++){

    snprintf(path, 64, pathTemplate,i);
    token = find_json_token(jsontoken, path);
    if(token){
      action = dParam0 = dParam1 = dParam2 = dParam3 = dParam4 = 0;
      json_int(token,"action",&action);
      if(action > 0){
        json_str(token,"name",&name,64);
        json_str(token,"file",&file,256);
        json_double(token,"dParam0",&dParam0);
        json_double(token,"dParam1",&dParam1);
        json_double(token,"dParam2",&dParam2);
        json_double(token,"dParam3",&dParam3);
        json_double(token,"dParam4",&dParam4);

      }
      //M2-M9,S index 2-9
      //userButtons index 11-20
      //M100-M119 index 21 -39
      //Special actions index 41 -48
      int actionIndex = indexOffset + i;
      int actionNameIndex = action > 0 && action < 10?action:10;
      if(actionNameIndex != 10){
        //printf("Set action index %d to %s\n",actionIndex, ACTION_NAMES[actionNameIndex]);

      }
      Interpreter->McodeActions[actionIndex].Action = action;
      Interpreter->McodeActions[actionIndex].dParams[0] = dParam0;
      Interpreter->McodeActions[actionIndex].dParams[1] = dParam1;
      Interpreter->McodeActions[actionIndex].dParams[2] = dParam2;
      Interpreter->McodeActions[actionIndex].dParams[3] = dParam3;
      Interpreter->McodeActions[actionIndex].dParams[4] = dParam4;


      //file should be nulled if not set.
      if(file == NULL || action == 0){
        Interpreter->McodeActions[actionIndex].String[0] = 0;
      } else {
        char absoluteFile[256];
        if (!absolutePath(file, absoluteFile)) {
          Interpreter->McodeActions[actionIndex].Action = 0;
          Interpreter->McodeActions[actionIndex].String[0] = 0;
          DoErrorMessage("Action file path outside the machine root or invalid");
          continue;
        }
        wcscpy_s(Interpreter->McodeActions[actionIndex].String, 256, kmx::strtowstr(absoluteFile));
      }

    } else {
      printf("Failed %s\n", pathTemplate);
    }
  }
  free(file);
  free(name);
}

#define MALLOC_CHAR_BUF(BUF, BUF_LEN) BUF = (char*) malloc (BUF_LEN * sizeof(char)); \
  if(BUF == NULL) { \
    printf("Error allocating memory"); \
    exit (1); \
  } \
  BUF[0] = '\0';

int WebController::CreateMessageBoxCallbackData(const char *title, const char *msg, int options, bool blocking, char **buf) {

  int buf_len = 128 + strlen(title) + strlen(msg);
  MALLOC_CHAR_BUF(*buf, buf_len);

  int id = callback_counter++;
  json_emit(*buf, buf_len, "{ s: i, s: { s: S, s: s, s: i, s: s, s: s }}",
      "id", id,
      "payload",
      "block",blocking?"true":"false",
      "type", CB_NAMES[CB_MESSAGEBOX],
      "options", options,
      "title", title,
      "message", msg);
  return id;
}

int WebController::CreateCompleteCallbackData(int status, int line_no, int sequence_number, const char *err, bool blocking, char **buf){

  int buf_len = 128 + strlen(err);
  MALLOC_CHAR_BUF(*buf, buf_len);

  int id = callback_counter++;
  json_emit(*buf, buf_len, "{ s: i, s: { s: S, s: s, s: i, s: i, s: i, s: s }}",
      "id", id,
      "payload",
      "block",blocking?"true":"false",
      "type", CB_NAMES[CB_COMPLETE],
      "line", line_no,
      "status", status,
      "sequence", sequence_number,
      "message", err);
  return id;

}
int WebController::CreateStatusCallbackData(int line_no, const char *msg, bool blocking, char **buf){

  int buf_len = 128 + strlen(msg);
  MALLOC_CHAR_BUF(*buf, buf_len);

  int id = callback_counter++;
  json_emit(*buf, buf_len, "{ s: i, s: { s: S, s: s, s: i, s: s }}",
      "id", id,
      "payload",
      "block", blocking?"true":"false",
      "type", CB_NAMES[CB_STATUS],
      "line", line_no,
      "message", msg);
  return id;
}

int WebController::CreateErrorMessageCallbackData(const char *msg, bool blocking, char **buf) {

  int buf_len = 128 + strlen(msg);
  MALLOC_CHAR_BUF(*buf, buf_len);

  int id = callback_counter++;
  json_emit(*buf, buf_len, "{ s: i, s: { s: S, s: s, s: s }}",
      "id", id,
      "payload",
      "block",blocking?"true":"false",
      "type", CB_NAMES[CB_ERR_MSG],
      "message", msg);
  return id;
}
int WebController::CreateConsoleCallbackData(const char *msg, bool blocking, char **buf){

  int buf_len = 128 + strlen(msg);
  MALLOC_CHAR_BUF(*buf, buf_len);

  int id = callback_counter++;
  json_emit(*buf, buf_len, "{ s: i, s: { s: S, s: s, s: s }}",
      "id", id,
      "payload",
      "block",blocking?"true":"false",
      "type", CB_NAMES[CB_CONSOLE],
      "message", msg);
  return id;

}
int WebController::CreateUserCallbackData(const char *msg, bool blocking, char **buf){
  
  int buf_len = 128 + strlen(msg);
  MALLOC_CHAR_BUF(*buf, buf_len);

  int id = callback_counter++;
  json_emit(*buf, buf_len, "{ s: i, s: { s: S, s: s, s: s }}",
      "id", id,
      "payload",
      "block",blocking?"true":"false",
      "type", CB_NAMES[CB_USER],
      "message", msg);
  return id;

}
int WebController::CreateMcodeUserCallbackData(int mCode, bool blocking, char **buf){

  int buf_len = 128;
  MALLOC_CHAR_BUF(*buf, buf_len);

  int id = callback_counter++;
  json_emit(*buf, buf_len,"{ s: i, s: { s: S, s: s, s: i }}",
      "id", id,
      "payload",
      "block",blocking?"true":"false",
      "type", CB_NAMES[CB_USER_M_CODE],
      "code", mCode);
  return id;
}
