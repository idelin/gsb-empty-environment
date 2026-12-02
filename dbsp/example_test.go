package dbsp_test

import (
	"fmt"
	"sort"

	"prescreen.local/ps-a75378464b/dbsp"
)

type exampleOrder struct {
	CustomerID int
	Region     string
	Amount     int
}

type exampleCustomer struct {
	ID     int
	Name   string
	Active bool
}

type exampleOrderLine struct {
	CustomerID int
	Region     string
	Amount     int
}

type exampleCustomerInfo struct {
	ID   int
	Name string
}

type exampleEnrichedOrder struct {
	Customer string
	Region   string
	Amount   int
}

func ExampleJoin() {
	orders := dbsp.NewTable[exampleOrder]()
	customers := dbsp.NewTable[exampleCustomer]()

	orderFilter := dbsp.NewFilter(func(order exampleOrder) bool {
		return order.Amount > 0
	})
	orderProject := dbsp.NewProject(func(order exampleOrder) exampleOrderLine {
		return exampleOrderLine{CustomerID: order.CustomerID, Region: order.Region, Amount: order.Amount}
	})
	orderDistinct := dbsp.NewDistinct[exampleOrderLine]()

	customerFilter := dbsp.NewFilter(func(customer exampleCustomer) bool {
		return customer.Active
	})
	customerProject := dbsp.NewProject(func(customer exampleCustomer) exampleCustomerInfo {
		return exampleCustomerInfo{ID: customer.ID, Name: customer.Name}
	})

	join := dbsp.NewJoin(
		func(line exampleOrderLine) int { return line.CustomerID },
		func(customer exampleCustomerInfo) int { return customer.ID },
		func(line exampleOrderLine, customer exampleCustomerInfo) exampleEnrichedOrder {
			return exampleEnrichedOrder{Customer: customer.Name, Region: line.Region, Amount: line.Amount}
		},
	)
	regionTotal := dbsp.NewSumBy(
		func(event exampleEnrichedOrder) string { return event.Region },
		func(event exampleEnrichedOrder) int { return event.Amount },
	)

	firstOrderDelta := dbsp.ZSet[exampleOrder]{
		{CustomerID: 1, Region: "east", Amount: 10}: 2,
		{CustomerID: 2, Region: "west", Amount: 5}:  1,
	}
	firstCustomerDelta := dbsp.ZSet[exampleCustomer]{
		{ID: 1, Name: "alice", Active: true}: 1,
		{ID: 2, Name: "bob", Active: false}:  1,
	}
	orders.Apply(firstOrderDelta)
	customers.Apply(firstCustomerDelta)

	firstOrderDistinct := orderDistinct.Step(
		orderProject.Step(orderFilter.Step(firstOrderDelta)),
	)
	firstCustomerInfo := customerProject.Step(customerFilter.Step(firstCustomerDelta))
	firstJoinDelta := join.Apply(firstOrderDistinct, firstCustomerInfo)
	regionTotal.Step(firstJoinDelta)

	// Second step: remove the duplicated east line completely, insert an
	// unmatched east order, and activate Bob on the west side in the same
	// batch. The join must add the west pair through A_prev ⋈ ΔB and remove
	// the east aggregate group when its only joined row disappears.
	secondOrderDelta := dbsp.ZSet[exampleOrder]{
		{CustomerID: 1, Region: "east", Amount: 10}: -2,
		{CustomerID: 3, Region: "east", Amount: 7}:  1,
	}
	secondCustomerDelta := customers.Update(
		exampleCustomer{ID: 2, Name: "bob", Active: false},
		exampleCustomer{ID: 2, Name: "bob", Active: true},
	)
	orders.Apply(secondOrderDelta)

	secondOrderDistinct := orderDistinct.Step(
		orderProject.Step(orderFilter.Step(secondOrderDelta)),
	)
	secondCustomerInfo := customerProject.Step(customerFilter.Step(secondCustomerDelta))
	secondJoinDelta := join.Apply(secondOrderDistinct, secondCustomerInfo)
	regionTotal.Step(secondJoinDelta)

	rows := regionTotal.Current().Entries()
	sort.Slice(rows, func(i, j int) bool {
		return rows[i].Value.Group < rows[j].Value.Group
	})
	for _, row := range rows {
		fmt.Printf("%s=%d\n", row.Value.Group, row.Value.Sum)
	}

	// Output:
	// west=5
}
