package dbsp_test

import (
	"fmt"
	"math/rand"
	"testing"

	"prescreen.local/ps-a75378464b/dbsp"
)

var (
	metricKinds  = []string{"click", "view", "buy"}
	userNames    = []string{"alice", "bob", "carol", "dave", "eve"}
	userTiers    = []string{"gold", "silver", "bronze"}
	metricUsers  = []int{1, 2, 3, 4, 5, 6, 7}
	scoreChoices = []int{-4, -3, -2, -1, 0, 1, 2, 3, 4}
)

type metricRow struct {
	ID     int
	UserID int
	Kind   string
	Score  int
	Active bool
}

type userRow struct {
	ID     int
	Name   string
	Tier   string
	Active bool
}

type metricFact struct {
	UserID int
	Kind   string
	Score  int
}

type userInfo struct {
	ID   int
	Name string
	Tier string
}

type enrichedEvent struct {
	Kind  string
	Tier  string
	Score int
}

func randomMetricRow(r *rand.Rand) metricRow {
	return metricRow{
		ID:     r.Intn(5),
		UserID: metricUsers[r.Intn(len(metricUsers))],
		Kind:   metricKinds[r.Intn(len(metricKinds))],
		Score:  scoreChoices[r.Intn(len(scoreChoices))],
		Active: r.Intn(2) == 0,
	}
}

func randomUserRow(r *rand.Rand) userRow {
	return userRow{
		ID:     r.Intn(5) + 1,
		Name:   userNames[r.Intn(len(userNames))],
		Tier:   userTiers[r.Intn(len(userTiers))],
		Active: r.Intn(2) == 0,
	}
}

func mutateMetric(r *rand.Rand, table *dbsp.Table[metricRow]) dbsp.ZSet[metricRow] {
	current := table.Current()
	if current.Len() == 0 {
		return table.Insert(randomMetricRow(r))
	}

	switch r.Intn(10) {
	case 0, 1, 2, 3, 4:
		return table.Insert(randomMetricRow(r))
	case 5, 6, 7:
		entries := current.Entries()
		return table.Delete(entries[r.Intn(len(entries))].Value)
	default:
		entries := current.Entries()
		old := entries[r.Intn(len(entries))].Value
		next := old
		switch r.Intn(5) {
		case 0:
			next.ID = r.Intn(5)
		case 1:
			next.UserID = metricUsers[r.Intn(len(metricUsers))]
		case 2:
			next.Kind = metricKinds[r.Intn(len(metricKinds))]
		case 3:
			next.Score = scoreChoices[r.Intn(len(scoreChoices))]
		case 4:
			next.Active = !old.Active
		}
		if next == old {
			next.Score = scoreChoices[(scoreIndex(old.Score)+1)%len(scoreChoices)]
		}
		return table.Update(old, next)
	}
}

func mutateUser(r *rand.Rand, table *dbsp.Table[userRow]) dbsp.ZSet[userRow] {
	current := table.Current()
	if current.Len() == 0 {
		return table.Insert(randomUserRow(r))
	}

	switch r.Intn(10) {
	case 0, 1, 2, 3, 4:
		return table.Insert(randomUserRow(r))
	case 5, 6, 7:
		entries := current.Entries()
		return table.Delete(entries[r.Intn(len(entries))].Value)
	default:
		entries := current.Entries()
		old := entries[r.Intn(len(entries))].Value
		next := old
		switch r.Intn(5) {
		case 0:
			next.ID = r.Intn(5) + 1
		case 1:
			next.Name = userNames[r.Intn(len(userNames))]
		case 2:
			next.Tier = userTiers[r.Intn(len(userTiers))]
		case 3:
			next.Active = !old.Active
		case 4:
			next.Name = userNames[(userNameIndex(old.Name)+1)%len(userNames)]
		}
		if next == old {
			next.Active = !old.Active
		}
		return table.Update(old, next)
	}
}

func mutateMetricBatch(r *rand.Rand, table *dbsp.Table[metricRow], maxOperations int) dbsp.ZSet[metricRow] {
	batch := dbsp.NewZSet[metricRow]()
	if maxOperations < 1 {
		maxOperations = 1
	}
	operationCount := 1 + r.Intn(maxOperations)
	for range operationCount {
		batch.AddAll(mutateMetric(r, table))
	}
	return batch
}

func mutateUserBatch(r *rand.Rand, table *dbsp.Table[userRow], maxOperations int) dbsp.ZSet[userRow] {
	batch := dbsp.NewZSet[userRow]()
	if maxOperations < 1 {
		maxOperations = 1
	}
	operationCount := 1 + r.Intn(maxOperations)
	for range operationCount {
		batch.AddAll(mutateUser(r, table))
	}
	return batch
}

func scoreIndex(score int) int {
	for i, candidate := range scoreChoices {
		if candidate == score {
			return i
		}
	}
	return 0
}

func userNameIndex(name string) int {
	for i, candidate := range userNames {
		if candidate == name {
			return i
		}
	}
	return 0
}

func metricIsActiveFact(row metricRow) bool {
	return row.Active && row.Score >= 0
}

func metricToFact(row metricRow) metricFact {
	return metricFact{UserID: row.UserID, Kind: row.Kind, Score: row.Score}
}

func userIsActive(row userRow) bool {
	return row.Active
}

func userToInfo(row userRow) userInfo {
	return userInfo{ID: row.ID, Name: row.Name, Tier: row.Tier}
}

func factUserKey(fact metricFact) int { return fact.UserID }

func userInfoIDKey(user userInfo) int { return user.ID }

func combineEvent(fact metricFact, user userInfo) enrichedEvent {
	return enrichedEvent{Kind: fact.Kind, Tier: user.Tier, Score: fact.Score}
}

func enrichedKind(event enrichedEvent) string { return event.Kind }
func enrichedScore(event enrichedEvent) int   { return event.Score }

func assertZSetEqual[T comparable](t *testing.T, got dbsp.ZSet[T], want dbsp.ZSet[T], label string) {
	t.Helper()
	if !got.Equal(want) {
		t.Fatalf("%s mismatch\nincremental: %s\nfull recompute: %s", label, got.String(), want.String())
	}
}

func TestRandomGraphMatchesFullRecomputation(t *testing.T) {
	for seed := int64(1); seed <= 24; seed++ {
		t.Run(fmt.Sprintf("seed-%02d", seed), func(t *testing.T) {
			rng := rand.New(rand.NewSource(seed*1009 + 17))
			runRandomGraphSequence(t, rng, 400, 3)
		})
	}
}

func TestRandomGraphSingleOperationSteps(t *testing.T) {
	for seed := int64(101); seed <= 112; seed++ {
		t.Run(fmt.Sprintf("seed-%03d", seed), func(t *testing.T) {
			rng := rand.New(rand.NewSource(seed*1009 + 17))
			runRandomGraphSequence(t, rng, 300, 1)
		})
	}
}

func runRandomGraphSequence(t *testing.T, rng *rand.Rand, steps int, maxBatchOperations int) {
	t.Helper()

	metricTable := dbsp.NewTable[metricRow]()
	userTable := dbsp.NewTable[userRow]()

	metricFilter := dbsp.NewFilter(metricIsActiveFact)
	metricProject := dbsp.NewProject(metricToFact)
	metricDistinct := dbsp.NewDistinct[metricFact]()

	userFilter := dbsp.NewFilter(userIsActive)
	userProject := dbsp.NewProject(userToInfo)

	join := dbsp.NewJoin(factUserKey, userInfoIDKey, combineEvent)
	countByKind := dbsp.NewCountBy(enrichedKind)
	sumScoreByKind := dbsp.NewSumBy(enrichedKind, enrichedScore)
	minScoreByKind := dbsp.NewMinBy(enrichedKind, enrichedScore)
	maxScoreByKind := dbsp.NewMaxBy(enrichedKind, enrichedScore)

	metricFilterAcc := dbsp.NewZSet[metricRow]()
	metricProjectAcc := dbsp.NewZSet[metricFact]()
	metricDistinctAcc := dbsp.NewZSet[metricFact]()
	userFilterAcc := dbsp.NewZSet[userRow]()
	userProjectAcc := dbsp.NewZSet[userInfo]()
	joinAcc := dbsp.NewZSet[enrichedEvent]()
	countAcc := dbsp.NewZSet[dbsp.CountRow[string]]()
	sumAcc := dbsp.NewZSet[dbsp.SumRow[string, int]]()
	minAcc := dbsp.NewZSet[dbsp.ExtremeRow[string, int]]()
	maxAcc := dbsp.NewZSet[dbsp.ExtremeRow[string, int]]()

	for step := 1; step <= steps; step++ {
		mode := rng.Intn(100)
		var metricDelta dbsp.ZSet[metricRow]
		var userDelta dbsp.ZSet[userRow]

		switch {
		case mode < 50:
			metricDelta = mutateMetricBatch(rng, metricTable, maxBatchOperations)
		case mode < 80:
			userDelta = mutateUserBatch(rng, userTable, maxBatchOperations)
		default:
			// Both sides change in the same DBSP step; this exercises the
			// ΔA⋈ΔB term and simultaneous filter/projection crossings.
			metricDelta = mutateMetricBatch(rng, metricTable, maxBatchOperations)
			userDelta = mutateUserBatch(rng, userTable, maxBatchOperations)
		}

		metricFilterDelta := metricFilter.Step(metricDelta)
		metricProjectDelta := metricProject.Step(metricFilterDelta)
		metricDistinctDelta := metricDistinct.Step(metricProjectDelta)

		userFilterDelta := userFilter.Step(userDelta)
		userProjectDelta := userProject.Step(userFilterDelta)

		joinDelta := join.Apply(metricDistinctDelta, userProjectDelta)
		countDelta := countByKind.Step(joinDelta)
		sumDelta := sumScoreByKind.Step(joinDelta)
		minDelta := minScoreByKind.Step(joinDelta)
		maxDelta := maxScoreByKind.Step(joinDelta)

		metricFilterAcc.AddAll(metricFilterDelta)
		metricProjectAcc.AddAll(metricProjectDelta)
		metricDistinctAcc.AddAll(metricDistinctDelta)
		userFilterAcc.AddAll(userFilterDelta)
		userProjectAcc.AddAll(userProjectDelta)
		joinAcc.AddAll(joinDelta)
		countAcc.AddAll(countDelta)
		sumAcc.AddAll(sumDelta)
		minAcc.AddAll(minDelta)
		maxAcc.AddAll(maxDelta)

		wantMetricFilter := dbsp.FilterZSet(metricTable.Current(), metricIsActiveFact)
		wantMetricProject := dbsp.ProjectZSet(wantMetricFilter, metricToFact)
		wantMetricDistinct := dbsp.DistinctZSet(wantMetricProject)
		wantUserFilter := dbsp.FilterZSet(userTable.Current(), userIsActive)
		wantUserProject := dbsp.ProjectZSet(wantUserFilter, userToInfo)
		wantJoin := dbsp.JoinZSet(
			wantMetricDistinct, wantUserProject, factUserKey, userInfoIDKey, combineEvent,
		)
		wantCount := dbsp.CountByZSet(wantJoin, enrichedKind)
		wantSum := dbsp.SumByZSet(wantJoin, enrichedKind, enrichedScore)
		wantMin := dbsp.MinByZSet(wantJoin, enrichedKind, enrichedScore)
		wantMax := dbsp.MaxByZSet(wantJoin, enrichedKind, enrichedScore)

		label := fmt.Sprintf("step %d", step)
		assertZSetEqual(t, metricFilterAcc, wantMetricFilter, label+" metric filter")
		assertZSetEqual(t, metricProjectAcc, wantMetricProject, label+" metric projection")
		assertZSetEqual(t, metricDistinctAcc, wantMetricDistinct, label+" metric distinct accumulated")
		assertZSetEqual(t, metricDistinct.Current(), wantMetricDistinct, label+" metric distinct state")
		assertZSetEqual(t, userFilterAcc, wantUserFilter, label+" user filter")
		assertZSetEqual(t, userProjectAcc, wantUserProject, label+" user projection")
		assertZSetEqual(t, joinAcc, wantJoin, label+" join accumulated")
		assertZSetEqual(t, join.Current(), wantJoin, label+" join state")
		assertZSetEqual(t, countAcc, wantCount, label+" count accumulated")
		assertZSetEqual(t, countByKind.Current(), wantCount, label+" count state")
		assertZSetEqual(t, sumAcc, wantSum, label+" sum accumulated")
		assertZSetEqual(t, sumScoreByKind.Current(), wantSum, label+" sum state")
		assertZSetEqual(t, minAcc, wantMin, label+" min accumulated")
		assertZSetEqual(t, minScoreByKind.Current(), wantMin, label+" min state")
		assertZSetEqual(t, maxAcc, wantMax, label+" max accumulated")
		assertZSetEqual(t, maxScoreByKind.Current(), wantMax, label+" max state")
	}
}

func TestRandomDistinctCriticalFlips(t *testing.T) {
	for seed := int64(1); seed <= 16; seed++ {
		t.Run(fmt.Sprintf("seed-%02d", seed), func(t *testing.T) {
			rng := rand.New(rand.NewSource(seed*7919 + 3))
			table := dbsp.NewTable[int]()
			distinct := dbsp.NewDistinct[int]()
			accumulated := dbsp.NewZSet[int]()

			for step := 1; step <= 400; step++ {
				delta := dbsp.NewZSet[int]()
				if table.Current().Len() == 0 || rng.Intn(3) == 0 {
					value := rng.Intn(5)
					weight := rng.Intn(3) + 1
					delta.Add(value, weight)
					table.Apply(delta)
				} else {
					entries := table.Current().Entries()
					entry := entries[rng.Intn(len(entries))]
					delta.Add(entry.Value, -1)
					table.Apply(delta)
				}

				output := distinct.Step(delta)
				accumulated.AddAll(output)
				want := dbsp.DistinctZSet(table.Current())
				assertZSetEqual(t, accumulated, want, fmt.Sprintf("distinct accumulated step %d", step))
				assertZSetEqual(t, distinct.Current(), want, fmt.Sprintf("distinct state step %d", step))
			}
		})
	}
}
