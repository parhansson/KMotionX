/*
 * KMXController.cpp
 *
 *  Created on: 17 dec. 2015
 *      Author: parhansson
 */

#include "KmxController.h"

#include <ctype.h>
#include <dirent.h>
#include <stdlib.h>
#include <unistd.h>
#include "utils.h"
#include "handler.h"
//namespace kmx {

//TODO Implement support for blocking callback in poll thread

KmxController::KmxController(CGCodeInterpreter *interpreter)
/*:AbstractController()*/{
  Interpreter = interpreter;

  CM = Interpreter->CoordMotion;
  km = CM->KMotionDLL;
  mq = new MessageQueue(this);
  settings_file = new FileStatus();
  current_gcode_file = new FileStatus();

  performPostHaltCommand = false;
  currentLine = 0;
  
  
  connected = false;
  offline = getenv("KMX_WEB_OFFLINE") && !strcmp(getenv("KMX_WEB_OFFLINE"), "1");
  interpreting = false;
  simulate = Interpreter->CoordMotion->m_Simulate;

  // Offline previews have no hardware status read to initialize these fields.
  memset(&main_status, 0, sizeof(main_status));
  tval_poll_callbacks = {};
  tval_status = {};

  jogTimeoutMs = KMX_DEFAULT_JOG_TIMEOUT_MS;
  if (const char *envTimeout = getenv("KMX_JOG_TIMEOUT_MS")) {
    int parsed = atoi(envTimeout);
    if (parsed >= 100 && parsed <= 5000) {
      jogTimeoutMs = parsed;
    }
  }
  memset(jogActive, 0, sizeof(jogActive));
  memset(jogLastRefresh, 0, sizeof(jogLastRefresh));

  runningMdi = false;
  savedCurrentLine = 0;
  mdiTempFile[0] = '\0';

}

KmxController::~KmxController() {
  StopAllJogs();
  cleanupMdiTempFile();
  if (!offline) km->ReleaseToken();
  if (Interpreter) delete Interpreter;
  if (CM) delete CM;
  if (km) delete km;
  if (settings_file) delete settings_file;
  if (current_gcode_file) delete current_gcode_file;

}

void KmxController::Shutdown(){
  StopAllJogs();
  cleanupMdiTempFile();
  if (offline) return;
  // release token since server might still be running
  km->ReleaseToken();
  km->Disconnect();
}
int KmxController::Initialize(){
  if (offline) {
    setSimulationMode(true);
    if (Setup()) return -1;
    UpdateMotionParams();
    log_info("Offline file/UI preview: hardware access and motion API disabled");
    return 0;
  }

  int type = BOARD_TYPE_UNKNOWN;

  if(km->CheckKMotionVersion(&type,false, false)){
    //enter simulation mode?
    log_info("CheckKMotionVersion failed. Simulation mode active.");
    setSimulationMode(true);
  }


  if(Setup()){
    printf("Setup failed.\n");
    return -1;
  }

  UpdateMotionParams();

  //Try without simulation on startup
  setSimulationMode(false);
  
  if(km->WaitToken(false,100) == KMOTION_LOCKED){
    connected = true;
    if(readStatus()){
      connected = false;
    } else {
      //if (FirstStartup)
      //{
        //FirstStartup=false;
        if (Interpreter->InvokeAction(ACTION_PROG_START,FALSE))  // Special Command
        {
          AfxMessageBox("Unable to perform Startup Action");
        }
      //}

    }
    
    km->ReleaseToken();

  }
  return 0;
}

int KmxController::readStatus(){
  //TODO need to get status with HOST_JOB_ACTIVE_BIT set 
  //to prevent jogging and such
  //if (ThreadIsExecuting) HostStatus += HOST_JOB_ACTIVE_BIT;
  int result = km->GetStatus(main_status,false); //already locked
  if(result){
      //log_info("GetStatus failed: %d", result);
      setSimulationMode(true);
      Interpreter->Abort();
      // error reading status
      km->Failed();
      debug("GetStatus failed\n");
   } 

  return result;
}


void KmxController::setSimulationMode(bool enable){
    simulate = Interpreter->CoordMotion->m_Simulate = enable;
}

int KmxController::InvokeAction(int action, bool FlushBeforeUnbufferedOperation){
    return Interpreter->InvokeAction(action,FlushBeforeUnbufferedOperation);  // invoke action number
}

void KmxController::LoadMachineConfiguration(const char* path){
  settings_file->SetFile(path);
}
void KmxController::LoadGcode(const char* path){
  if(!interpreting){
      if (current_gcode_file->SetFile(path)) {
          currentLine = 0;
      }
  }
}

void KmxController::Simulate() {
  if (!interpreting) {
    setSimulationMode(!simulate);
  }
}
void KmxController::Step(){
  if (!interpreting/* && Interpreter->GetHalt()*/) {
    interpret(2, current_gcode_file->path , currentLine, currentLine, false);
  }
}
void KmxController::Reset(){
  currentLine = 0;
  if (!interpreting) {
    CM->m_PreviouslyStopped = STOPPED_NONE;
  }
}

void KmxController::CycleStart() {
  if (interpreting) {
    Halt();
  } else {
    // Only initialize the interpreter when starting from the top. After a Halt it has restored
    // its state at the stopped line (units, modes, offsets) and CoordMotion knows where in that
    // line motion stopped. Initializing threw both away. KMotionCNC never restarts here either
    interpret(2, current_gcode_file->path , currentLine, -1, currentLine == 0);
  }

}
void KmxController::Halt() {
  StopAllJogs();
  if (interpreting) {
    performPostHaltCommand=true;
    Interpreter->Halt();
  }
}

void KmxController::EmergencyStop()
{
  StopAllJogs();
  if(km->WaitToken(false, 1000) == KMOTION_LOCKED){
    char s[MAX_LINE];
    int i;

    for (i=1;i<N_USER_THREADS;i++)   // kill all user programs except Thread #1
    {
      snprintf(s, MAX_LINE, "Kill %d", i+1);

      if (km->WriteLine(s)){
        log_info("Command failed: %s\n", s);
        km->ReleaseToken();
        return;
      }
    }

    Interpreter->Halt();

    Interpreter->Abort();

    for (i=0;i<N_CHANNELS_KFLOP;i++)             // disable all servo channels
    {
      snprintf(s, MAX_LINE, "DISABLEAXIS%d",i);
      if (km->WriteLine(s)){
        log_info("Command failed: %s\n", s);
        km->ReleaseToken();
        return;
      }
    }
    km->ReleaseToken();
  }
  Interpreter->InvokeAction(ACTION_STOP,FALSE);  // Do Special Action
}
void KmxController::DoErrorMessage(const char * msg){
  km->DoErrMsg(msg);
}

void KmxController::Jog(int axis, int speed){
  if (offline || axis < 0 || axis >= KMX_MAX_JOG_AXES) {
    return;
  }
  char command[32];
  snprintf(command, sizeof(command), "Jog%d=%d", axis, speed);

  if (speed == 0) { // Stop jog
    jogActive[axis] = false;
    km->WriteLine(command);
  } else { // Start or refresh jog heartbeat
    if (!km->WriteLine(command)) {
      jogActive[axis] = true;
      gettimeofday(&jogLastRefresh[axis], NULL);
    }
  }
}

void KmxController::StopAllJogs() {
  for (int i = 0; i < KMX_MAX_JOG_AXES; i++) {
    if (jogActive[i]) {
      Jog(i, 0);
    }
  }
}

void KmxController::checkJogDeadman() {
  if (offline) {
    return;
  }
  bool anyActive = false;
  for (int i = 0; i < KMX_MAX_JOG_AXES; i++) {
    if (jogActive[i]) {
      anyActive = true;
      break;
    }
  }
  if (!anyActive) {
    return;
  }
  struct timeval now, diff;
  gettimeofday(&now, NULL);
  for (int i = 0; i < KMX_MAX_JOG_AXES; i++) {
    if (!jogActive[i]) {
      continue;
    }
    timersub(&now, &jogLastRefresh[i], &diff);
    long elapsedMs = diff.tv_sec * 1000 + diff.tv_usec / 1000;
    if (elapsedMs >= jogTimeoutMs) {
      log_info("Jog deadman timeout on axis %d (%ld ms >= %d ms); stopping jog",
               i, elapsedMs, jogTimeoutMs);
      Jog(i, 0);
    }
  }
}

void KmxController::cleanupMdiTempFile() {
  if (mdiTempFile[0] != '\0') {
    unlink(mdiTempFile);
    mdiTempFile[0] = '\0';
  }
}

int KmxController::Mdi(const char *gcode) {
  if (offline || interpreting || gcode == NULL) {
    return -1;
  }
  const char *start = gcode;
  while (*start && isspace((unsigned char)*start)) {
    start++;
  }
  size_t len = strlen(start);
  while (len > 0 && isspace((unsigned char)start[len - 1])) {
    len--;
  }
  if (len == 0) {
    return -1;
  }
  for (size_t i = 0; i < len; i++) {
    if (start[i] == '\r' || start[i] == '\n') {
      return -1; // Single G-code line only
    }
  }

  cleanupMdiTempFile();
  char tmpl[256];
  snprintf(tmpl, sizeof(tmpl), "/tmp/kmx-mdi-XXXXXX");
  int fd = mkstemp(tmpl);
  if (fd < 0) {
    DoErrorMessage("Failed to create temporary MDI file");
    return -1;
  }
  FILE *fp = fdopen(fd, "w");
  if (!fp) {
    close(fd);
    unlink(tmpl);
    return -1;
  }
  if (fwrite(start, 1, len, fp) != len || fputc('\n', fp) == EOF) {
    fclose(fp);
    unlink(tmpl);
    return -1;
  }
  fclose(fp);

  snprintf(mdiTempFile, sizeof(mdiTempFile), "%s", tmpl);
  savedCurrentLine = currentLine;
  runningMdi = true;
  interpret(2, mdiTempFile, 0, 0, false);
  if (!interpreting && runningMdi) {
    // Immediate failure before callback ran
    currentLine = savedCurrentLine;
    runningMdi = false;
    cleanupMdiTempFile();
    return -1;
  }
  return 0;
}

int KmxController::SetFixture(int fixture) {
  if (offline || interpreting || fixture < 1 || fixture > 9) {
    return -1;
  }
  return Interpreter->ChangeFixtureNumber(fixture);
}

int KmxController::SetOrigin(int index, double x, double y, double z,
                             double a, double b, double c, double u, double v) {
  if (offline || interpreting || index < 0 || index > 9) {
    return -1;
  }
  return Interpreter->SetOrigin(index, x, y, z, a, b, c, u, v);
}

int KmxController::SetBlockDelete(bool enabled) {
  if (offline || interpreting || !Interpreter || !Interpreter->p_setup) {
    return -1;
  }
  Interpreter->p_setup->block_delete = enabled ? ON : OFF;
  return 0;
}

int KmxController::SetFeedRateOverride(double v) {
  if (offline || !CM) {
    return -1;
  }
  if (v < 0.01) v = 0.01;
  if (v > 5.0) v = 5.0;
  CM->SetFeedRateOverride(v);
  return 0;
}

int KmxController::SetSpindleRateOverride(double v) {
  if (offline || !CM) {
    return -1;
  }
  if (v < 0.01) v = 0.01;
  if (v > 5.0) v = 5.0;
  CM->SetSpindleRateOverride(v);
  return 0;
}
void KmxController::Feedhold(){
  //TODO wait token should be done globaly when handling requests that interact with board
  //if(km->WaitToken(false,100) == KMOTION_LOCKED)){
    char res[MAX_LINE];
    //WriteLineReadLine waits for token
    if(km->WriteLineReadLine("GetStopState", res)){
      debug("Read stop state failed");
    } else  {
      //int feedHold;
      if (res[0] == '0') {
        //Not stopping
        //feedHold = 1;
        Interpreter->InvokeAction(ACTION_FEEDHOLD,FALSE);  // Do Special Action
        km->WriteLine("StopImmediate0");
      } else {
        //Stopping or stopped
        //feedHold = 0;
        Interpreter->InvokeAction(ACTION_RESUME,FALSE);  // Do Special Action
        km->WriteLine("StopImmediate1");
      }
    }
    //km->ReleaseToken();
  //}
}

void KmxController::interpret(int BoardType,char *InFile,int start,int end,bool restart) {
  if (!interpreting) {
    //These are not needed if not CheckForResume is implemented
    //Interpreter->CoordMotion->ClearAbort();
    //Interpreter->CoordMotion->m_AxisDisabled=false;
    //Interpreter->CoordMotion->ClearHalt();
    //TODO CheckForResume
    Interpreter->InvokeAction(ACTION_CYCLE_START,FALSE);  // Do Special Action
    // Initializing the interpreter used to be the only thing that passed settings changes to the
    // trajectory planner. KMotionCNC also does this before every run
    CM->SetTPParams();
    if (!restart && !simulate) {
      ForgetStopIfMoved();
    }
    // Set before the interpreter thread starts. A short program can complete (and clear
    // interpreting in OnCompleteCallback) before Interpret() returns
    interpreting = true;
    if (Interpreter->Interpret(BoardType, kmx::strtowstr(InFile).c_str(), start, end, restart,
         ::StatusCallback, ::CompleteCallback)) {
      interpreting = false;
    }
  }
}

// If the machine was moved (jogged) after a Halt, KMotionCNC asks how to get back to where it
// stopped. There is no such dialog here, so continue the stopped line from where the machine is
// now, as initializing the interpreter used to do. Otherwise a stopped arc would start from the
// old stop point and the axes would jump there
void KmxController::ForgetStopIfMoved(){
  double x, y, z, a, b, c;

  if (!CM->m_PreviouslyStopped || CM->ReadCurAbsPosition(&x, &y, &z, &a, &b, &c, true)) return;

  if ((CM->x_axis >= 0 && x != CM->m_StoppedMachinex) ||
      (CM->y_axis >= 0 && y != CM->m_StoppedMachiney) ||
      (CM->z_axis >= 0 && z != CM->m_StoppedMachinez) ||
      (CM->a_axis >= 0 && a != CM->m_StoppedMachinea) ||
      (CM->b_axis >= 0 && b != CM->m_StoppedMachineb) ||
      (CM->c_axis >= 0 && c != CM->m_StoppedMachinec)) {
    log_info("Machine moved since it stopped. Resuming line %d from here", currentLine + 1);
    CM->m_PreviouslyStopped = STOPPED_NONE;
  }
}

void KmxController::UpdateMotionParams(){
  char fileName[256];
  if (!absolutePath(settings_file->path, fileName)) {
    DoErrorMessage("Invalid machine settings path");
    return;
  }

  MappedFile mmFile;
  if(mmapNamedFile(mmFile, fileName)){
    log_info("Failed to map file: %s", fileName);
    return;
  }
  SetMotionParams(mmFile.addr, mmFile.filesize);

  unmapFile(mmFile);
}


void KmxController::OnStatusCallback(int line_no, const char *msg) {
  //This is a non blocking call from other thread to be enqueued in poll thread
  char * buf = NULL; 
  bool blocking = false;
  if (!runningMdi) {
    currentLine = line_no;
  }
  int id = CreateStatusCallbackData(line_no, msg, blocking, &buf);
  mq->EnqueueCallback(id, buf, blocking);

  if(buf != NULL) {
    free(buf);
  }  
}


void KmxController::OnCompleteCallback(int status, int line_no, int sequence_number,const char *err) {
  //This is a non blocking call from other thread to be enqueued in poll thread
  char * buf = NULL; 
  bool blocking = false;
  interpreting = false;
  if (runningMdi) {
    currentLine = savedCurrentLine;
    runningMdi = false;
    cleanupMdiTempFile();
  } else {
    currentLine = line_no;
  }

  if (performPostHaltCommand)
  {
    performPostHaltCommand=false;
    InvokeAction(ACTION_HALT,FALSE);  // Do Special Action
  }

  int id = CreateCompleteCallbackData(status, line_no, sequence_number, err, blocking, &buf);
  // 1005 means the program stopped where it can be resumed. After a Halt that completion
  // carries the text "GCode Aborted", which is not an error, so it goes to the status log
  // only. Real errors keep going to the error log
  if(strlen(err)>0 && status != 1005){
    OnErrorMessageCallback(err);
  }

  mq->EnqueueCallback(id, buf, blocking);

  if(buf != NULL) {
    free(buf);
  }  
}

void KmxController::OnErrorMessageCallback(const char *msg) {
  //This is a non blocking call enqueue in poll thread
  char * buf = NULL;  
  bool blocking = false;
  int id = CreateErrorMessageCallbackData(msg, blocking, &buf);
  mq->EnqueueCallback(id, buf, false);

  if(buf != NULL) {
    free(buf);
  }

}

int KmxController::OnConsoleCallback(const char *msg) {
  //This is a non blocking call even though it has a return value.. strange
  //Not even sure this happens in another thread
  char * buf = NULL;
  bool blocking = false;
  int id = CreateConsoleCallbackData(msg, blocking, &buf);
  int result = mq->EnqueueCallback(id, buf, blocking);

  if(buf != NULL) {
    free(buf);
  }
  return result; // returning a stack value? int is ok right?
}

int KmxController::OnMessageBoxCallback(const char *title, const char *msg, int options) {
  
  char * buf = NULL;
  bool blocking = false;
  //non blocking MB_OK?
  if ((options & (MB_YESNO | MB_OKCANCEL)) == (MB_YESNO | MB_OKCANCEL)) {
    blocking = true;
  }

  //TODO handle blocking messagebox
  int id = CreateMessageBoxCallbackData(title, msg, options, blocking, &buf);
  int result = mq->EnqueueCallback(id, buf, blocking);
  
  if(buf != NULL) {
    free(buf);
  }
  return result; // returning a stack value? int is ok right?
}


int KmxController::OnUserCallback(const char *msg) {
  //This is a blocking call. A bit trickier
  char * buf = NULL;
  bool blocking = true;
  int id = CreateUserCallbackData(msg, blocking, &buf);
  int result = mq->EnqueueCallback(id, buf, blocking);
  if(buf != NULL) {
    free(buf);
  }
  debug("UserCallback result: %d", result);
  return result;
}

int KmxController::OnMcodeUserCallback(int mCode) {
  //This is a blocking call. A bit trickier
  //Currently not supported.
  //1 start thread
  //2 enqueu callback to poll thread
  //3 wait for answer in poll thread
  //4 poll thread gets answer form client
  //5 mutex or whatever wait lock used is relased
  //thred
  //wait for thread join;
  //or just sleep short amount of time in a loop until condition true (answer i poll thred)
  //mutex in poll to update linked list of callbacks waiting for answer
  //the thread needs to wait for timeout and then issue the request again in poll thread
  //if gui is closed and reopened
  //instantiate a struct and wait for a signal/variable in that struct
  char * buf = NULL;
  bool blocking = true;
  int id = CreateMcodeUserCallbackData(mCode, blocking, &buf);
  int result = mq->EnqueueCallback(id, buf, blocking);
  if(buf != NULL) {
    free(buf);
  }  
  debug("UserMCallback result: %d", result);
  return result;

}

void KmxController::Acknowledge(int id, int returnValue) {
  mq->Acknowledge(id, returnValue);
}

void KmxController::Poll() {
  if (offline) {
    if (msPast(&tval_status, 200)) UpdateClient();
    return;
  }
  checkJogDeadman();
  //poll is called every at least every 100 ms but can be alot more often
  if(msPast(&tval_poll_callbacks,200)){
    //debug("polling callbacks");
    mq->PollCallbacks();
  }

  //only perform poll when locked
  //Timeout must be short enough not to be reentering if multiple threads are calling poll
  if(msPast(&tval_status,200)){
    int result = km->WaitToken(false,100);
    if(result == KMOTION_LOCKED){
      if(!connected){
        //changed from not connected to connected
        log_info("Connected to KFLOP");
      }
      connected = true;
      if(!simulate){
        // Note only service the console
        // after we have the token so we
        // are sure of no getting blocked
        if(km->ServiceConsole()){
            //TODO not verified that this works.
            DoErrorMessage(">ServiceConsole Failed\n");
        }
      }

      readStatus();
      km->ReleaseToken();

      // The DROs need to know which KFLOP channels are X,Y,Z... The interpreter only asks
      // KFLOP when a program starts, so refresh it here too (also picks up init program changes)
      if(!simulate && !interpreting){
        int x, y, z, a, b, c;
        Interpreter->CoordMotion->GetAxisDefinitions(&x, &y, &z, &a, &b, &c);
      }

      //TODO
      //if(!simulate){
      //ServiceKFLOPCommands();
      //}

    } else {
      connected = false;
    }
    UpdateClient();

  }

}
bool KmxController::msPast(struct timeval *tval_last, int ms){
  struct timeval tval_current, tval_result;
  if(tval_last == NULL){
    gettimeofday(tval_last, NULL);
    return true;
  }
  gettimeofday(&tval_current, NULL);
  timersub(&tval_current, tval_last, &tval_result);

  if(tval_result.tv_sec*1000000+tval_result.tv_usec > ms*1000){
    gettimeofday(tval_last, NULL);
    return true;
  }
  return false;
}

//} /* namespace KMX */
