#include <stdio.h>
#include <string.h>
	
#include "XModem.h"
#ifdef UTEST
#include "CppUTestExt/MockSupport.h"
#endif
const unsigned char XModem::NACK = 21;
const unsigned char XModem::ACK =  6;

const unsigned char XModem::SOH =  1;
const unsigned char XModem::EOT =  4;
const unsigned char XModem::CAN =  0x18;

const int XModem::receiveDelay=7000;
const int XModem::rcvRetryLimit = 10;
const int XModem::sndRetryLimit = 10;
const int XModem::eotRetryLimit = 10;
//Wait long enough to ride out brief link drops while idle between
//frames. Falling back to the old 100ms here meant any glitch that
//delayed the next SOH past 100ms tripped the default/garbage path
//and aborted the whole transfer.
const int XModem::frameStartTimeout = 3000;
const int XModem::purgeIdleDelay = 200;




XModem::XModem(int (*recvChar)(int msDelay), void (*sendChar)(char sym))
{
	this->sendChar = sendChar;
	this->recvChar = recvChar;
	this->dataHandler = NULL;
	
}
XModem::XModem(int (*recvChar)(int msDelay), void (*sendChar)(char sym), 
		bool (*dataHandler)(unsigned long number, char *buffer, int len))
{
	this->sendChar = sendChar;
	this->recvChar = recvChar;
	this->dataHandler = dataHandler;
	
}

bool XModem::dataAvail(int delay)
{
	if (this->byte != -1)
		return true;
	if ((this->byte = this->recvChar(delay)) != -1)
		return true;
	else
		return false;
		
}
int XModem::dataRead(int delay)
{
	int b;
	if(this->byte != -1)
	{
		b = this->byte;
		this->byte = -1;
		return b;
	}
	return this->recvChar(delay);
}
void XModem::dataWrite(char symbol)
{
	this->sendChar(symbol);
}
void XModem::purgeInput(void)
{
	// Discard the one-byte pushback first.
	this->byte = -1;
	// Then drain anything still arriving on the wire. Each successful
	// read resets the idle window, so a sender that is mid-frame can
	// finish dumping its bytes before we treat the line as quiet.
	while (this->recvChar(XModem::purgeIdleDelay) != -1) {
		// keep draining
	}
}
bool XModem::receiveFrameNo()
{
	unsigned char num = 
		(unsigned char)this->dataRead(XModem::receiveDelay);
	unsigned char invnum = 
		(unsigned char)this-> dataRead(XModem::receiveDelay);
	this->repeatedBlock = false;
	//check for repeated block
	if (invnum == (255-num) && num == this->blockNo-1) {
		this->repeatedBlock = true;
		return true;	
	}
	
	if(num != this-> blockNo || invnum != (255-num))
		return false;
	else
		return true;
}
bool XModem::receiveData()
{
	for(int i = 0; i < 128; i++) {
		int byte = this->dataRead(XModem::receiveDelay);
		if(byte != -1)
			this->buffer[i] = (unsigned char)byte;
		else
			return false;
	}
	return true;	
}
bool XModem::checkCrc()
{
	unsigned short frame_crc = ((unsigned char)this->
				dataRead(XModem::receiveDelay)) << 8;
	
	frame_crc |= (unsigned char)this->dataRead(XModem::receiveDelay);
	//now calculate crc on data
	unsigned short crc = this->crc16_ccitt(this->buffer, 128);
	
	if(frame_crc != crc)
		return false;
	else
		return true;
	
}
bool XModem::checkChkSum()
{
	unsigned char frame_chksum = (unsigned char)this->
						dataRead(XModem::receiveDelay);
	//calculate chksum
	unsigned char chksum = 0;
	for(int i = 0; i< 128; i++) {
		chksum += this->buffer[i];
	}
	if(frame_chksum == chksum)
		return true;
	else
		return false;
}
bool XModem::sendNack()
{
	this->dataWrite(XModem::NACK);	
	this->retries++;
	if(this->retries < XModem::rcvRetryLimit)
		return true;
	else
		return false;
	
}
bool XModem::receiveFrames(transfer_t transfer)
{
	this->blockNo = 1;
	this->blockNoExt = 1;
	this->retries = 0;
	while (1) {
		// Wait long enough for the sender to actually start the next
		// frame. A short 100ms wait used to drop us into the garbage
		// branch and abort on the slightest delay.
		int cmd = this->dataRead(XModem::frameStartTimeout);
		switch(cmd){
			case XModem::SOH:
				if (!this->receiveFrameNo()) {
					this->purgeInput();
					if (this->sendNack())
						break;
					else
						return false;
				}
				if (!this->receiveData()) {
					this->purgeInput();
					if (this->sendNack())
						break;
					else
						return false;

				};
				if (transfer == Crc) {
					if (!this->checkCrc()) {
						this->purgeInput();
						if (this->sendNack())
							break;
						else
							return false;
					}
				} else {
					if(!this->checkChkSum()) {
						this->purgeInput();
						if (this->sendNack())
							break;
						else
							return false;
					}
				}
				//callback
				if(this->dataHandler != NULL &&
				   this->repeatedBlock == false)
					if(!this->dataHandler(this->blockNoExt,
							  this->buffer, 128)) {
						return false;
					}
				//ack
				this->dataWrite(XModem::ACK);
				if(this->repeatedBlock == false)
				{
					this->blockNo++;
					this->blockNoExt++;
				}
				// Successful frame -- give the link a fresh
				// allowance of retries for the next one.
				this->retries = 0;
				break;
			case XModem::EOT:
				this->dataWrite(XModem::ACK);
				return true;
			case XModem::CAN:
				//Confirm a real cancel by requiring two CANs back
				//to back. A lone 0x18 from line noise must not
				//tear down the transfer.
				if(this->dataRead(XModem::frameStartTimeout) ==
						XModem::CAN) {
					this->dataWrite(XModem::ACK);
					return false;
				}
				//Treat the lone CAN as garbage: drain and NACK.
				this->purgeInput();
				if (this->sendNack())
					break;
				else
					return false;
			case -1:
				//Idle timeout while waiting for the next frame.
				//The sender may be slow or temporarily off the
				//air; prod it with a NACK and keep going up to
				//the retry limit.
				if (this->sendNack())
					break;
				else
					return false;
			default:
				//Unexpected byte on the line (noise or stale
				//data from a prior aborted frame). Drop it,
				//drain whatever else came with it, and NACK.
				this->purgeInput();
				if (this->sendNack())
					break;
				else
					return false;
		}

	}
}
void XModem::init()
{
	//set preread byte  	
	this->byte = -1;
}
bool XModem::receive()
{
	this->init();

	for (int i =0; i <  16; i++)
	{
		this->dataWrite('C');
		if (this->dataAvail(1000))
			return receiveFrames(Crc);

	}
	for (int i =0; i <  16; i++)
	{
		this->dataWrite(XModem::NACK);
		if (this->dataAvail(1000))
			return receiveFrames(ChkSum);
	}
	// Sender never showed up; report failure rather than fall off
	// the end of the function (undefined behaviour).
	return false;
}
unsigned short XModem::crc16_ccitt(char *buf, int size)
{
	unsigned short crc = 0;
	while (--size >= 0) {
		int i;
		crc ^= (unsigned short) *buf++ << 8;
		for (i = 0; i < 8; i++)
			if (crc & 0x8000)
				crc = crc << 1 ^ 0x1021;
			else
				crc <<= 1;
	}
	return crc;
}
unsigned char XModem::generateChkSum(void)
{
	//calculate chksum
	unsigned char chksum = 0;
	for(int i = 0; i< 128; i++) {
		chksum += this->buffer[i];
	}
	return chksum;
	
}

bool XModem::transmitFrames(transfer_t transfer)
{
	this->blockNo = 1;
	this->blockNoExt = 1;
	int frameRetries = 0;
	// use this only in unit tetsing
	//memset(this->buffer, 'A', 128);
	while(1)
	{
		//get data
		if (this->dataHandler != NULL)
		{
			if( false ==
			    this->dataHandler(this->blockNoExt, this->buffer,
			    128))
			{
				//end of transfer: send EOT and wait for ACK,
				//retrying a few times so that a single dropped
				//ACK on the closing handshake doesn't fail the
				//whole transfer.
				for (int i = 0; i < XModem::eotRetryLimit; i++) {
					this->sendChar(XModem::EOT);
					int eotRet = this->dataRead(XModem::receiveDelay);
					if (eotRet == XModem::ACK)
						return true;
					if (eotRet == XModem::CAN)
						return false;
					// NACK or timeout -> retry EOT
				}
				return false;

			}

		}
		else
		{
			//cancel transfer - send CAN twice
			this->sendChar(XModem::CAN);
			this->sendChar(XModem::CAN);
			//wait ACK
			if (this->dataRead(XModem::receiveDelay) ==
				XModem::ACK)
				return true;
			else
				return false;
		}
		//send SOH
		this->sendChar(XModem::SOH);
		//send frame number
		this->sendChar(this->blockNo);
		//send inv frame number
		this->sendChar((unsigned char)(255-(this->blockNo)));
		//send data
		for(int i = 0; i <128; i++)
			this->sendChar(this->buffer[i]);
		//send checksum or crc
		if (transfer == ChkSum) {
			this->sendChar(this->generateChkSum());
		} else {
			unsigned short crc;
			crc = this->crc16_ccitt(this->buffer, 128);

			this->sendChar((unsigned char)(crc >> 8));
			this->sendChar((unsigned char)(crc));

		}
		//Wait for ACK / NACK / CAN. Anything else (timeout or noise)
		//is treated as "no ACK yet" and counted against the per-frame
		//retry budget so a stuck channel can't loop forever.
		int ret = this->dataRead(XModem::receiveDelay);
		switch(ret)
		{
			case XModem::ACK: //data is ok - go to next chunk
				this->blockNo++;
				this->blockNoExt++;
				frameRetries = 0;
				continue;
			case XModem::NACK: //resend data
				if (++frameRetries > XModem::sndRetryLimit)
					return false;
				continue;
			case XModem::CAN: //abort transmision
				return false;
			default:
				//Timeout or stray byte. Resend the same frame
				//(blockNo not incremented) up to the retry
				//limit. The receiver will discard the duplicate
				//if it actually got the previous copy.
				if (++frameRetries > XModem::sndRetryLimit)
					return false;
				continue;
		}

	}
	return false;
}
bool XModem::transmit()
{
	int retry = 0;
	int sym;
	this->init();
	
	//wait for CRC transfer
	while(retry < 32)
	{
		if(this->dataAvail(1000))
		{
			sym = this->dataRead(1); //data is here - no delay
			if(sym == 'C')	
				return this->transmitFrames(Crc);
			if(sym == XModem::NACK)
				return this->transmitFrames(ChkSum);
		}
		retry++;
	}	
	return false;
}
