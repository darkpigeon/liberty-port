#include "common.h"

#include "AnimBlendAssociation.h"
#include "AnimBlendNode.h"

#ifdef ANIM_DELTA_COMPRESSION

void
CAnimBlendNode::Init(void)
{
	frameA = -1;
	remainingTime = 0.0f;
	sequence = nil;
	association = nil;
	player = nil;
}

void
CAnimBlendNode::Destroy(void)
{
	if(player){
		CAnimBlendPlayer::Free(player);
		player = nil;
	}
}

bool
CAnimBlendNode::Update(CVector &trans, CQuaternion &rot, float weight)
{
	bool looped = false;

	trans = CVector(0.0f, 0.0f, 0.0f);
	rot = CQuaternion(0.0f, 0.0f, 0.0f, 0.0f);

	if(player == nil || player->keyFrames != sequence->keyFrames){
		if(!FindKeyFrame(association->currentTime))
			return false;
	}

	if(association->IsRunning()){
		remainingTime -= association->timeStep;
		if(remainingTime <= 0.0f)
			looped = NextKeyFrame();
	}

	float blend = association->GetBlendAmount(weight);
	if(blend > 0.0f){
		float kfAdt = player->GetNextTimeDelta();
		float t = kfAdt == 0.0f ? 0.0f : (kfAdt - remainingTime) / kfAdt;
		if(player->type & CAnimBlendSequence::KF_TRANS){
			CVector kfdAt = player->GetNextTranslationDelta();
			CVector kfBt = player->GetPrevTranslation();
			trans = kfBt + t * kfdAt;
			trans *= blend;
		}
		if(player->type & CAnimBlendSequence::KF_ROT){
			CQuaternion kfAr = player->GetNextRotation();
			CQuaternion kfBr = player->GetPrevRotation();
			rot.Slerp(kfBr, kfAr, theta, invSin, t);
			rot *= blend;
		}
	}

	return looped;
}

// Moves a player on key frame by key frame, making only the rotations of
// the last two (the angle deltas have to be read frame by frame, but the
// rotation of each is sin/cos work that only the last two need).
struct CLazyKeyFrames
{
	CAnimBlendPlayer *p;
	CQuaternion before;	// next rotation before the first step
	uint16 prevY, prevP, prevR;
	bool prevNeg, lastNeg;
	int steps;

	CLazyKeyFrames(CAnimBlendPlayer *player) : p(player), steps(0) {}

	void Step(void){
		if(p->curFrame + 1 >= p->numFrames){
			// the player goes back to its first frame
			Flush();
			p->AdvanceFrame();
			return;
		}
		if(steps == 0){
			before = p->nextRotation;
		}else{
			prevY = p->predicted_y;
			prevP = p->predicted_p;
			prevR = p->predicted_r;
			prevNeg = lastNeg;
		}
		lastNeg = p->DecodeFrame();
		steps++;
	}
	// the player was sent back to the start: what's pending is no more
	void Drop(void) { steps = 0; }
	void Flush(void){
		if(steps == 0)
			return;
		if(steps == 1)
			p->currentRotation = before;
		else{
			p->currentRotation = CAnimBlendPlayer::FromSphericalFixed(prevY, prevP, prevR);
			if(prevNeg)
				p->currentRotation = -p->currentRotation;
		}
		p->nextRotation = CAnimBlendPlayer::FromSphericalFixed(p->predicted_y, p->predicted_p, p->predicted_r);
		if(lastNeg)
			p->nextRotation = -p->nextRotation;
		steps = 0;
	}
};

bool
CAnimBlendNode::NextKeyFrame(void)
{
	if(player == nil || player->numFrames <= 1)
		return false;

	bool looped = false;
	int guard = player->numFrames * 2 + 4;
	CLazyKeyFrames lazy(player);

	while(remainingTime <= 0.0f && --guard > 0){
		frameA++;

		if(frameA >= player->numFrames){
			// reached end of animation
			if(!association->IsRepeating()){
				frameA--;
				remainingTime = 0.0f;
				lazy.Flush();
				CalcDeltas();
				return false;
			}
			looped = true;
			frameA = 0;
		}
		lazy.Step();
		remainingTime += player->GetNextTimeDelta();
	}

	lazy.Flush();
	CalcDeltas();
	return looped;
}

// Set animation to time t
bool
CAnimBlendNode::FindKeyFrame(float t)
{
	if(sequence == nil || sequence->numFrames < 1 || sequence->keyFrames == nil)
		return false;

	if(player == nil){
		player = CAnimBlendPlayer::Alloc();
		if(player == nil)
			return false;
		player->Init(sequence->keyFrames, sequence->type, sequence->numFrames);
	}else if(player->keyFrames != sequence->keyFrames){
		player->Init(sequence->keyFrames, sequence->type, sequence->numFrames);
	}

	if(t < 0.0f)
		t = 0.0f;

	frameA = 0;
	player->SeekToStart();

	if(player->numFrames == 1){
		player->currentRotation = player->nextRotation;
		player->currentTranslation = player->nextTranslation;
		remainingTime = 0.0f;
	}else{
		// advance until t is between frameB and frameA
		CLazyKeyFrames lazy(player);
		frameA++;
		lazy.Step();
		int guard = player->numFrames * 2 + 4;
		while(t > player->GetNextTimeDelta() && --guard > 0){
			t -= player->GetNextTimeDelta();
			if(frameA + 1 >= player->numFrames){
				// reached end of animation
				if(!association->IsRepeating()){
					lazy.Flush();
					CalcDeltas();
					remainingTime = 0.0f;
					return false;
				}
				frameA = 0;
				lazy.Drop();
				player->SeekToStart();
			}
			frameA++;
			lazy.Step();
		}
		lazy.Flush();

		remainingTime = player->GetNextTimeDelta() - t;
		if(remainingTime < 0.0f)
			remainingTime = 0.0f;
	}

	CalcDeltas();
	return true;
}

void
CAnimBlendNode::CalcDeltas(void)
{
	if(player == nil || (player->type & CAnimBlendSequence::KF_ROT) == 0)
		return;
	CQuaternion kfAr = player->GetNextRotation();
	CQuaternion kfBr = player->GetPrevRotation();
	float cos = DotProduct(kfAr, kfBr);
	if(cos > 1.0f)
		cos = 1.0f;
	else if(cos < -1.0f)
		cos = -1.0f;
	theta = Acos(cos);
	invSin = theta == 0.0f ? 0.0f : 1.0f / Sin(theta);
}

void
CAnimBlendNode::GetCurrentTranslation(CVector &trans, float weight)
{
	trans = CVector(0.0f, 0.0f, 0.0f);

	if(player == nil || player->keyFrames != sequence->keyFrames){
		if(!FindKeyFrame(association->currentTime))
			return;
	}

	float blend = association->GetBlendAmount(weight);
	if(blend > 0.0f){
		float kfAdt = player->GetNextTimeDelta();
		float t = kfAdt == 0.0f ? 0.0f : (kfAdt - remainingTime) / kfAdt;
		if(player->type & CAnimBlendSequence::KF_TRANS){
			CVector kfdAt = player->GetNextTranslationDelta();
			CVector kfBt = player->GetPrevTranslation();
			trans = kfBt + t * kfdAt;
			trans *= blend;
		}
	}
}

void
CAnimBlendNode::GetEndTranslation(CVector &trans, float weight)
{
	trans = CVector(0.0f, 0.0f, 0.0f);

	float blend = association->GetBlendAmount(weight);
	if(blend > 0.0f){
		if(sequence && (sequence->type & CAnimBlendSequence::KF_TRANS)){
			CVector pos = sequence->GetEndTranslation();
			trans = pos * blend;
		}
	}
}

#else

void 
CAnimBlendNode::Init(void)
{
	frameA = -1;
	frameB = -1;
	remainingTime = 0.0f;
	sequence = nil;
	association = nil;
}

bool
CAnimBlendNode::Update(CVector &trans, CQuaternion &rot, float weight)
{
	bool looped = false;

	trans = CVector(0.0f, 0.0f, 0.0f);
	rot = CQuaternion(0.0f, 0.0f, 0.0f, 0.0f);

	if(association->IsRunning()){
		remainingTime -= association->timeStep;
		if(remainingTime <= 0.0f)
			looped = NextKeyFrame();
	}

	float blend = association->GetBlendAmount(weight);
	if(blend > 0.0f){
		KeyFrameTrans *kfA = (KeyFrameTrans*)sequence->GetKeyFrame(frameA);
		KeyFrameTrans *kfB = (KeyFrameTrans*)sequence->GetKeyFrame(frameB);
		float t = kfA->deltaTime == 0.0f ? 0.0f : (kfA->deltaTime - remainingTime)/kfA->deltaTime;
		if(sequence->type & CAnimBlendSequence::KF_TRANS){
			trans = kfB->translation + t*(kfA->translation - kfB->translation);
			trans *= blend;
		}
		if(sequence->type & CAnimBlendSequence::KF_ROT){
			rot.Slerp(kfB->rotation, kfA->rotation, theta, invSin, t);
			rot *= blend;
		}
	}

	return looped;
}

bool
CAnimBlendNode::NextKeyFrame(void)
{
	bool looped;

	if(sequence->numFrames <= 1)
		return false;

	looped = false;
	frameB = frameA;

	// Advance as long as we have to
	while(remainingTime <= 0.0f){
		frameA++;

		if(frameA >= sequence->numFrames){
			// reached end of animation
			if(!association->IsRepeating()){
				frameA--;
				remainingTime = 0.0f;
				return false;
			}
			looped = true;
			frameA = 0;
		}

		remainingTime += sequence->GetKeyFrame(frameA)->deltaTime;
	}

	frameB = frameA - 1;
	if(frameB < 0)
		frameB += sequence->numFrames;

	CalcDeltas();
	return looped;
}

// Set animation to time t
bool
CAnimBlendNode::FindKeyFrame(float t)
{
	if(sequence->numFrames < 1)
		return false;

	frameA = 0;
	frameB = frameA;

	if(sequence->numFrames >= 2){
		frameA++;

		// advance until t is between frameB and frameA
		while(t > sequence->GetKeyFrame(frameA)->deltaTime){
			t -= sequence->GetKeyFrame(frameA)->deltaTime;
			frameB = frameA++;
			if(frameA >= sequence->numFrames){
				// reached end of animation
				if(!association->IsRepeating())
					return false;
				frameA = 0;
				frameB = 0;
			}
		}

		remainingTime = sequence->GetKeyFrame(frameA)->deltaTime - t;
	}

	CalcDeltas();
	return true;
}

void
CAnimBlendNode::CalcDeltas(void)
{
	if((sequence->type & CAnimBlendSequence::KF_ROT) == 0)
		return;
	KeyFrame *kfA = sequence->GetKeyFrame(frameA);
	KeyFrame *kfB = sequence->GetKeyFrame(frameB);
	float cos = DotProduct(kfA->rotation, kfB->rotation);
	if(cos > 1.0f)
		cos = 1.0f;
	theta = Acos(cos);
	invSin = theta == 0.0f ?  0.0f : 1.0f/Sin(theta);
}

void
CAnimBlendNode::GetCurrentTranslation(CVector &trans, float weight)
{
	trans = CVector(0.0f, 0.0f, 0.0f);

	float blend = association->GetBlendAmount(weight);
	if(blend > 0.0f){
		KeyFrameTrans *kfA = (KeyFrameTrans*)sequence->GetKeyFrame(frameA);
		KeyFrameTrans *kfB = (KeyFrameTrans*)sequence->GetKeyFrame(frameB);
		float t = (kfA->deltaTime - remainingTime)/kfA->deltaTime;
		if(sequence->type & CAnimBlendSequence::KF_TRANS){
			trans = kfB->translation + t*(kfA->translation - kfB->translation);
			trans *= blend;
		}
	}
}

void
CAnimBlendNode::GetEndTranslation(CVector &trans, float weight)
{
	trans = CVector(0.0f, 0.0f, 0.0f);

	float blend = association->GetBlendAmount(weight);
	if(blend > 0.0f){
		KeyFrameTrans *kf = (KeyFrameTrans*)sequence->GetKeyFrame(sequence->numFrames-1);
		if(sequence->type & CAnimBlendSequence::KF_TRANS)
			trans = kf->translation * blend;
	}
}

#endif // ANIM_DELTA_COMPRESSION
